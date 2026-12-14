package main

import (
	"embed"
	"encoding/json"
	"fmt"
	"io"
	"log"
	"net"
	"net/http"
	"strings"
	"sync"
	"time"
)

//go:embed web/index.html
var webFS embed.FS

// Hub fans state updates out to every connected phone.
type Hub struct {
	mu   sync.Mutex
	subs map[chan []byte]struct{}
}

func NewHub() *Hub { return &Hub{subs: map[chan []byte]struct{}{}} }

func (h *Hub) Subscribe() chan []byte {
	ch := make(chan []byte, 4)
	h.mu.Lock()
	h.subs[ch] = struct{}{}
	h.mu.Unlock()
	return ch
}

func (h *Hub) Unsubscribe(ch chan []byte) {
	h.mu.Lock()
	delete(h.subs, ch)
	h.mu.Unlock()
}

// Broadcast never blocks: a slow phone skips updates and gets the next
// full state instead.
func (h *Hub) Broadcast(b []byte) {
	h.mu.Lock()
	defer h.mu.Unlock()
	for ch := range h.subs {
		select {
		case ch <- b:
		default:
		}
	}
}

func (h *Hub) Count() int {
	h.mu.Lock()
	defer h.mu.Unlock()
	return len(h.subs)
}

const tokenCookie = "stemlive_token"

type Server struct {
	svc  *Service
	pair *Pairing
}

func (srv *Server) Handler() http.Handler {
	mux := http.NewServeMux()
	mux.HandleFunc("/", srv.index)
	mux.HandleFunc("/pair-code", srv.pairCode)
	mux.HandleFunc("/api/pair", srv.apiPair)
	mux.HandleFunc("/api/state", srv.auth(srv.apiState))
	mux.HandleFunc("/api/events", srv.auth(srv.apiEvents))
	mux.HandleFunc("/api/cmd", srv.auth(srv.apiCmd))
	return securityHeaders(mux)
}

func securityHeaders(next http.Handler) http.Handler {
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("X-Content-Type-Options", "nosniff")
		w.Header().Set("X-Frame-Options", "DENY")
		w.Header().Set("Referrer-Policy", "no-referrer")
		w.Header().Set("Content-Security-Policy", "default-src 'self'; script-src 'self' 'unsafe-inline'; style-src 'self' 'unsafe-inline'; connect-src 'self'")
		next.ServeHTTP(w, r)
	})
}

func isLoopback(r *http.Request) bool {
	host, _, err := net.SplitHostPort(r.RemoteAddr)
	if err != nil {
		return false
	}
	ip := net.ParseIP(host)
	return ip != nil && ip.IsLoopback()
}

func requestToken(r *http.Request) string {
	if c, err := r.Cookie(tokenCookie); err == nil {
		return c.Value
	}
	if h := r.Header.Get("Authorization"); strings.HasPrefix(h, "Bearer ") {
		return strings.TrimPrefix(h, "Bearer ")
	}
	return ""
}

// auth lets in paired phones, and anything on the laptop itself.
func (srv *Server) auth(next http.HandlerFunc) http.HandlerFunc {
	return func(w http.ResponseWriter, r *http.Request) {
		if isLoopback(r) || srv.pair.Valid(requestToken(r)) {
			next(w, r)
			return
		}
		writeJSON(w, http.StatusUnauthorized, map[string]any{"ok": false, "error": "not paired"})
	}
}

func writeJSON(w http.ResponseWriter, code int, v any) {
	w.Header().Set("Content-Type", "application/json")
	w.Header().Set("Cache-Control", "no-store")
	w.WriteHeader(code)
	_ = json.NewEncoder(w).Encode(v)
}

func (srv *Server) index(w http.ResponseWriter, r *http.Request) {
	if r.URL.Path != "/" {
		http.NotFound(w, r)
		return
	}
	b, _ := webFS.ReadFile("web/index.html")
	w.Header().Set("Content-Type", "text/html; charset=utf-8")
	w.Header().Set("Cache-Control", "no-store")
	w.Write(b)
}

// pairCode shows the code, but only in a browser on the laptop.
func (srv *Server) pairCode(w http.ResponseWriter, r *http.Request) {
	if !isLoopback(r) {
		http.Error(w, "open this page on the laptop", http.StatusForbidden)
		return
	}
	code, exp := srv.pair.Code()
	if r.URL.Query().Get("format") == "json" {
		writeJSON(w, 200, map[string]any{"code": code, "expires": exp, "addresses": lanAddresses()})
		return
	}
	w.Header().Set("Content-Type", "text/html; charset=utf-8")
	w.Header().Set("Cache-Control", "no-store")
	fmt.Fprintf(w, `<!doctype html><meta name=viewport content="width=device-width"><meta http-equiv=refresh content=5>
<title>Pair a phone</title><body style="font:20px system-ui;text-align:center;padding:2em">
<p>On your phone, open</p>%s<p>and type this code:</p><p style="font-size:64px;letter-spacing:.2em"><b>%s</b></p>
<p style="color:#666">The code works once and changes every 10 minutes.</p>`, addressList(), code)
}

func addressList() string {
	var b strings.Builder
	for _, a := range lanAddresses() {
		fmt.Fprintf(&b, "<p><b>http://%s</b></p>", a)
	}
	return b.String()
}

var listenPort = "8765"

func lanAddresses() []string {
	var out []string
	ifaces, _ := net.Interfaces()
	for _, ifc := range ifaces {
		if ifc.Flags&net.FlagUp == 0 || ifc.Flags&net.FlagLoopback != 0 {
			continue
		}
		addrs, _ := ifc.Addrs()
		for _, a := range addrs {
			if ipn, ok := a.(*net.IPNet); ok && ipn.IP.To4() != nil {
				out = append(out, ipn.IP.String()+":"+listenPort)
			}
		}
	}
	return out
}

func (srv *Server) apiPair(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		http.Error(w, "POST only", http.StatusMethodNotAllowed)
		return
	}
	var req struct {
		Code string `json:"code"`
		Name string `json:"name"`
	}
	if err := json.NewDecoder(io.LimitReader(r.Body, 4096)).Decode(&req); err != nil {
		writeJSON(w, 400, map[string]any{"ok": false, "error": "bad request"})
		return
	}
	token, err := srv.pair.Pair(strings.TrimSpace(req.Code), req.Name)
	if err != nil {
		time.Sleep(500 * time.Millisecond) // slow down guessing
		writeJSON(w, 403, map[string]any{"ok": false, "error": err.Error()})
		return
	}
	log.Printf("paired a new phone (%s) from %s", req.Name, r.RemoteAddr)
	http.SetCookie(w, &http.Cookie{Name: tokenCookie, Value: token, Path: "/", MaxAge: 365 * 24 * 3600,
		HttpOnly: true, SameSite: http.SameSiteStrictMode})
	writeJSON(w, 200, map[string]any{"ok": true})
}

func (srv *Server) apiState(w http.ResponseWriter, r *http.Request) {
	writeJSON(w, 200, srv.svc.State())
}

// apiEvents streams the full state as server-sent events. The browser's
// EventSource reconnects on its own, and every connection starts with the
// full current state, so a phone that drops off the network picks up
// exactly where the engine is. The engine never waits for the phone.
func (srv *Server) apiEvents(w http.ResponseWriter, r *http.Request) {
	fl, ok := w.(http.Flusher)
	if !ok {
		http.Error(w, "streaming unsupported", 500)
		return
	}
	w.Header().Set("Content-Type", "text/event-stream")
	w.Header().Set("Cache-Control", "no-store")
	w.Header().Set("X-Accel-Buffering", "no")
	ch := srv.svc.hub.Subscribe()
	defer srv.svc.hub.Unsubscribe(ch)
	send := func(b []byte) bool {
		_ = http.NewResponseController(w).SetWriteDeadline(time.Now().Add(5 * time.Second))
		if _, err := fmt.Fprintf(w, "retry: 1000\ndata: %s\n\n", b); err != nil {
			return false
		}
		fl.Flush()
		return true
	}
	if b, err := json.Marshal(srv.svc.State()); err == nil && !send(b) {
		return
	}
	ping := time.NewTicker(15 * time.Second)
	defer ping.Stop()
	for {
		select {
		case <-r.Context().Done():
			return
		case b := <-ch:
			if !send(b) {
				return
			}
		case <-ping.C:
			if _, err := fmt.Fprint(w, ": ping\n\n"); err != nil {
				return
			}
			fl.Flush()
		}
	}
}

func (srv *Server) apiCmd(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		http.Error(w, "POST only", http.StatusMethodNotAllowed)
		return
	}
	// Requiring JSON means another web page cannot post here without a
	// CORS preflight, which this server never answers.
	if !strings.HasPrefix(r.Header.Get("Content-Type"), "application/json") {
		writeJSON(w, 415, map[string]any{"ok": false, "error": "send JSON"})
		return
	}
	var c Command
	if err := json.NewDecoder(io.LimitReader(r.Body, 16384)).Decode(&c); err != nil {
		writeJSON(w, 400, map[string]any{"ok": false, "error": "bad request"})
		return
	}
	if err := srv.svc.Command(c); err != nil {
		writeJSON(w, 200, map[string]any{"ok": false, "error": err.Error()})
		return
	}
	writeJSON(w, 200, map[string]any{"ok": true})
}

package main

import (
	"bufio"
	"encoding/binary"
	"encoding/json"
	"fmt"
	"math"
	"net"
	"net/http"
	"net/http/httptest"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"sync"
	"testing"
	"time"
)

// fakeEngine speaks the engine's socket protocol well enough to test the
// service without audio hardware.
type fakeEngine struct {
	t        *testing.T
	path     string
	ln       net.Listener
	mu       sync.Mutex
	song     string
	version  string
	playing  bool
	position float64
	loop     [3]float64
	tracks   []map[string]any
	log      []string
	conns    []net.Conn
}

func newFakeEngine(t *testing.T, path string) *fakeEngine {
	f := &fakeEngine{t: t, path: path}
	f.start()
	return f
}

func (f *fakeEngine) start() {
	os.Remove(f.path)
	ln, err := net.Listen("unix", f.path)
	if err != nil {
		f.t.Fatal(err)
	}
	f.ln = ln
	go func() {
		for {
			c, err := ln.Accept()
			if err != nil {
				return
			}
			f.mu.Lock()
			f.conns = append(f.conns, c)
			f.mu.Unlock()
			go f.serve(c)
		}
	}()
}

// crash drops every connection and forgets the song, like a restart.
func (f *fakeEngine) crash() {
	f.ln.Close()
	f.mu.Lock()
	for _, c := range f.conns {
		c.Close()
	}
	f.conns = nil
	f.song, f.version, f.playing, f.position, f.tracks = "", "", false, 0, nil
	f.mu.Unlock()
}

func (f *fakeEngine) commands() []string {
	f.mu.Lock()
	defer f.mu.Unlock()
	return append([]string(nil), f.log...)
}

func (f *fakeEngine) serve(c net.Conn) {
	var wmu sync.Mutex
	write := func(v any) {
		b, _ := json.Marshal(v)
		wmu.Lock()
		c.Write(append(b, '\n'))
		wmu.Unlock()
	}
	done := make(chan struct{})
	defer close(done)
	go func() {
		tk := time.NewTicker(20 * time.Millisecond)
		defer tk.Stop()
		for {
			select {
			case <-done:
				return
			case <-tk.C:
			}
			f.mu.Lock()
			st := map[string]any{"type": "status", "song": f.song, "version": f.version, "playing": f.playing,
				"position": f.position, "duration": 60.0, "loading": false, "time_scale": 1.0,
				"loop":   map[string]any{"enabled": f.loop[2] != 0, "start": f.loop[0], "end": f.loop[1]},
				"tracks": f.tracks, "master": 0.708, "counters": map[string]any{}}
			f.mu.Unlock()
			write(st)
		}
	}()
	sc := bufio.NewScanner(c)
	sc.Buffer(make([]byte, 1<<16), 1<<20)
	for sc.Scan() {
		fields := strings.Split(sc.Text(), "\t")
		f.mu.Lock()
		f.log = append(f.log, sc.Text())
		var ev map[string]any
		ok := true
		switch fields[0] {
		case "load":
			same := f.song == fields[1]
			f.song, f.version = fields[1], fields[2]
			f.tracks = nil
			for i := 4; i+1 < len(fields); i += 2 {
				if _, err := os.Stat(fields[i+1]); err != nil {
					ok = false
				}
				f.tracks = append(f.tracks, map[string]any{"name": fields[i], "gain": 1.0, "mute": false, "solo": false, "peak": 0.0})
			}
			if !same {
				f.position, f.playing = 0, false
			}
			ev = map[string]any{"type": "event", "event": "loaded", "song": f.song, "version": f.version, "kept_position": same}
		case "play":
			f.playing = true
		case "pause":
			f.playing = false
		case "seek":
			fmt.Sscan(fields[1], &f.position)
		case "gain", "mute", "solo":
			found := false
			for _, tr := range f.tracks {
				if tr["name"] == fields[1] {
					var v float64
					fmt.Sscan(fields[2], &v)
					tr[fields[0]] = v
					if fields[0] != "gain" {
						tr[fields[0]] = v != 0
					}
					found = true
				}
			}
			ok = found
		case "loop":
			fmt.Sscan(fields[1], &f.loop[0])
			fmt.Sscan(fields[2], &f.loop[1])
			fmt.Sscan(fields[3], &f.loop[2])
		}
		f.mu.Unlock()
		if ok {
			write(map[string]any{"type": "ack", "cmd": fields[0]})
		} else {
			write(map[string]any{"type": "error", "cmd": fields[0], "message": "bad"})
		}
		if ev != nil {
			time.Sleep(10 * time.Millisecond)
			write(ev)
		}
	}
}

func writeTestWav(t *testing.T, path string, rate int, seconds float64) {
	n := int(float64(rate) * seconds)
	buf := make([]byte, 44+n*2)
	copy(buf, "RIFF")
	binary.LittleEndian.PutUint32(buf[4:], uint32(36+n*2))
	copy(buf[8:], "WAVEfmt ")
	binary.LittleEndian.PutUint32(buf[16:], 16)
	binary.LittleEndian.PutUint16(buf[20:], 1)
	binary.LittleEndian.PutUint16(buf[22:], 1)
	binary.LittleEndian.PutUint32(buf[24:], uint32(rate))
	binary.LittleEndian.PutUint32(buf[28:], uint32(rate*2))
	binary.LittleEndian.PutUint16(buf[32:], 2)
	binary.LittleEndian.PutUint16(buf[34:], 16)
	copy(buf[36:], "data")
	binary.LittleEndian.PutUint32(buf[40:], uint32(n*2))
	for i := 0; i < n; i++ {
		binary.LittleEndian.PutUint16(buf[44+i*2:], uint16(int16(8000*math.Sin(2*math.Pi*220*float64(i)/float64(rate)))))
	}
	if err := os.WriteFile(path, buf, 0o644); err != nil {
		t.Fatal(err)
	}
}

func makeStems(t *testing.T, dir string, names ...string) {
	os.MkdirAll(dir, 0o755)
	for _, n := range names {
		writeTestWav(t, filepath.Join(dir, n+".wav"), 44100, 2)
	}
}

func waitFor(t *testing.T, what string, cond func() bool) {
	t.Helper()
	deadline := time.Now().Add(5 * time.Second)
	for time.Now().Before(deadline) {
		if cond() {
			return
		}
		time.Sleep(20 * time.Millisecond)
	}
	t.Fatalf("timed out waiting for %s", what)
}

func TestImportOrdersStemsAndMakesClick(t *testing.T) {
	tmp := t.TempDir()
	src := filepath.Join(tmp, "src")
	makeStems(t, src, "other", "vocals", "drums", "bass", "piano", "guitar")
	os.WriteFile(filepath.Join(src, "notes.txt"), []byte("ignored"), 0o644)
	lib, _ := NewLibrary(filepath.Join(tmp, "data"))
	s, err := lib.Import(src, ImportOptions{Name: "My Song!", BPM: 120})
	if err != nil {
		t.Fatal(err)
	}
	want := "vocals,drums,bass,piano,guitar,other,click"
	if got := strings.Join(s.Tracks, ","); got != want {
		t.Fatalf("tracks %s, want %s", got, want)
	}
	if s.ID != "my-song" {
		t.Fatalf("id %q", s.ID)
	}
	info, err := readWavInfo(filepath.Join(lib.VersionDir(s.ID, "normal"), "click.wav"))
	if err != nil || info.Rate != 44100 || math.Abs(info.Seconds()-2) > 0.01 {
		t.Fatalf("click %+v %v", info, err)
	}
	s2, err := lib.Import(src, ImportOptions{Name: "My Song!"})
	if err != nil || s2.ID != "my-song-2" || contains(s2.Tracks, "click") {
		t.Fatalf("second import %+v %v", s2, err)
	}
	if _, err := lib.Import(filepath.Join(tmp, "nothing"), ImportOptions{}); err == nil {
		t.Fatal("empty folder should fail")
	}
	if ents, _ := os.ReadDir(lib.dir); len(ents) != 2 {
		t.Fatalf("leftover import folders: %d entries", len(ents))
	}
}

func TestPairing(t *testing.T) {
	tmp := t.TempDir()
	p, _ := NewPairing(tmp)
	code, _ := p.Code()
	if _, err := p.Pair("000000x", ""); err == nil {
		t.Fatal("wrong code accepted")
	}
	tok, err := p.Pair(code, "test phone")
	if err != nil || !p.Valid(tok) {
		t.Fatalf("pair: %v", err)
	}
	if _, err := p.Pair(code, ""); err == nil {
		t.Fatal("a code must only work once")
	}
	p2, _ := NewPairing(tmp)
	if !p2.Valid(tok) {
		t.Fatal("token should survive a restart")
	}
	if b, _ := os.ReadFile(filepath.Join(tmp, "paired-devices.json")); strings.Contains(string(b), tok) {
		t.Fatal("raw token stored on disk")
	}
	for i := 0; i < maxCodeFailure; i++ {
		p.Pair("bad", "")
	}
	if c2, _ := p.Code(); c2 == code {
		t.Fatal("code should change after too many failures")
	}
}

type harness struct {
	tmp  string
	lib  *Library
	eng  *EngineClient
	svc  *Service
	fake *fakeEngine
	stop chan struct{}
	song Song
}

func newHarness(t *testing.T) *harness {
	tmp, err := os.MkdirTemp("", "sl")
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { os.RemoveAll(tmp) })
	h := &harness{tmp: tmp}
	src := filepath.Join(tmp, "src")
	makeStems(t, src, "vocals", "drums", "bass", "piano", "guitar", "other", "click")
	data := filepath.Join(tmp, "data")
	h.lib, _ = NewLibrary(data)
	h.song, err = h.lib.Import(src, ImportOptions{Name: "Test"})
	if err != nil {
		t.Fatal(err)
	}
	sock := filepath.Join(tmp, "e.sock")
	h.fake = newFakeEngine(t, sock)
	pair, _ := NewPairing(data)
	h.eng = NewEngineClient(sock)
	h.svc = NewService(data, h.lib, h.eng, pair)
	h.stop = make(chan struct{})
	go h.eng.Run()
	go h.svc.Run(h.stop)
	t.Cleanup(func() { close(h.stop); h.eng.Close(); h.fake.crash() })
	waitFor(t, "engine connection", func() bool { _, ok := h.svc.Status(); return ok })
	return h
}

func TestLoadAppliesSavedMixAndRestoresAfterEngineRestart(t *testing.T) {
	h := newHarness(t)
	must := func(err error) {
		t.Helper()
		if err != nil {
			t.Fatal(err)
		}
	}
	must(h.svc.Command(Command{Op: "song", Song: h.song.ID}))
	waitFor(t, "load", func() bool { st, _ := h.svc.Status(); return st.Song == h.song.ID && !h.svc.State()["loading"].(bool) })
	must(h.svc.Command(Command{Op: "gain", Track: "drums", Value: 0.5}))
	must(h.svc.Command(Command{Op: "solo", Track: "bass", On: true}))
	must(h.svc.Command(Command{Op: "loop", Start: 4, End: 8.5, Enabled: true}))
	must(h.svc.Command(Command{Op: "loop_save", Name: "Chorus"}))
	must(h.svc.Command(Command{Op: "seek", Seconds: 12}))
	if err := h.svc.Command(Command{Op: "loop", Start: 5, End: 4}); err == nil {
		t.Fatal("backwards loop accepted")
	}
	// Settings reach the disk shortly after.
	waitFor(t, "song.json saved", func() bool {
		s, _ := h.lib.Get(h.song.ID)
		return s.Mix["drums"].Gain == 0.5 && s.Mix["bass"].Solo && len(s.Loops) == 1 && s.Loops[0].Name == "Chorus" && s.Loop.End == 8.5
	})
	waitFor(t, "position saved", func() bool { s, _ := h.lib.Get(h.song.ID); return math.Abs(s.LastPosition-12) < 0.01 })

	// The engine dies and comes back empty: the service reloads the song
	// with the saved mix, loop and position, paused.
	h.fake.crash()
	h.fake.mu.Lock()
	h.fake.log = nil
	h.fake.mu.Unlock()
	h.fake.start()
	waitFor(t, "reload after restart", func() bool {
		return strings.Contains(strings.Join(h.fake.commands(), "\n"), "seek\t")
	})
	waitFor(t, "restore", func() bool {
		st, ok := h.svc.Status()
		return ok && st.Song == h.song.ID && math.Abs(st.Position-12) < 0.01 && st.Loop.Enabled && st.Loop.End == 8.5
	})
	cmds := strings.Join(h.fake.commands(), "\n")
	for _, want := range []string{"gain\tdrums\t0.500000", "solo\tbass\t1", "loop\t4.000000\t8.500000\t1", "seek\t12.000000"} {
		if !strings.Contains(cmds, want) {
			t.Errorf("after restart the engine never got %q\n---\n%s", want, cmds)
		}
	}
	if strings.Contains(cmds, "\nplay") {
		t.Error("restore should leave playback paused")
	}
}

func TestPhoneDisconnectDoesNotStopPlaybackAndReconnectGetsFullState(t *testing.T) {
	h := newHarness(t)
	pair, _ := NewPairing(filepath.Join(h.tmp, "data"))
	srv := httptest.NewServer((&Server{svc: h.svc, pair: pair}).Handler())
	defer func() { srv.CloseClientConnections(); srv.Close() }()
	if err := h.svc.Command(Command{Op: "song", Song: h.song.ID}); err != nil {
		t.Fatal(err)
	}
	waitFor(t, "load", func() bool { st, _ := h.svc.Status(); return st.Song == h.song.ID && !h.svc.State()["loading"].(bool) })

	post := func(body string) map[string]any {
		r, err := http.Post(srv.URL+"/api/cmd", "application/json", strings.NewReader(body))
		if err != nil {
			t.Fatal(err)
		}
		defer r.Body.Close()
		var m map[string]any
		json.NewDecoder(r.Body).Decode(&m)
		return m
	}
	if m := post(`{"op":"play"}`); m["ok"] != true {
		t.Fatalf("play: %v", m)
	}
	// A phone connects, reads one update and vanishes mid-stream.
	r, err := http.Get(srv.URL + "/api/events")
	if err != nil {
		t.Fatal(err)
	}
	br1 := bufio.NewReader(r.Body)
	for line, _ := br1.ReadString('\n'); !strings.HasPrefix(line, "data: "); line, _ = br1.ReadString('\n') {
	}
	r.Body.Close()
	time.Sleep(200 * time.Millisecond)
	if st, _ := h.svc.Status(); !st.Playing {
		t.Fatal("playback stopped when the phone went away")
	}
	waitFor(t, "phone unsubscribed", func() bool { return h.svc.hub.Count() == 0 })
	// It comes back and the first message is the full current state.
	r2, err := http.Get(srv.URL + "/api/events")
	if err != nil {
		t.Fatal(err)
	}
	defer r2.Body.Close()
	br := bufio.NewReader(r2.Body)
	var data string
	for i := 0; i < 5 && data == ""; i++ {
		l, _ := br.ReadString('\n')
		if strings.HasPrefix(l, "data: ") {
			data = strings.TrimPrefix(strings.TrimSpace(l), "data: ")
		}
	}
	var st map[string]any
	if err := json.Unmarshal([]byte(data), &st); err != nil {
		t.Fatalf("first event is not state: %q", data)
	}
	eng, _ := st["engine"].(map[string]any)
	if eng == nil || eng["playing"] != true || st["song"] == nil {
		t.Fatalf("reconnect state incomplete: %v", st)
	}
	// Non-JSON posts are refused (cross-site protection).
	r3, _ := http.Post(srv.URL+"/api/cmd", "text/plain", strings.NewReader(`{"op":"pause"}`))
	if r3.StatusCode != 415 {
		t.Fatalf("text/plain post got %d", r3.StatusCode)
	}
}

func TestRemoteClientNeedsPairing(t *testing.T) {
	h := newHarness(t)
	pair, _ := NewPairing(filepath.Join(h.tmp, "data"))
	srv := &Server{svc: h.svc, pair: pair}
	handler := srv.Handler()
	req := httptest.NewRequest("GET", "/api/state", nil)
	req.RemoteAddr = "192.168.1.50:5555"
	w := httptest.NewRecorder()
	handler.ServeHTTP(w, req)
	if w.Code != 401 {
		t.Fatalf("unpaired phone got %d", w.Code)
	}
	req = httptest.NewRequest("GET", "/pair-code", nil)
	req.RemoteAddr = "192.168.1.50:5555"
	w = httptest.NewRecorder()
	handler.ServeHTTP(w, req)
	if w.Code != 403 {
		t.Fatalf("phone could read the pairing code: %d", w.Code)
	}
	code, _ := pair.Code()
	req = httptest.NewRequest("POST", "/api/pair", strings.NewReader(`{"code":"`+code+`","name":"p"}`))
	req.RemoteAddr = "192.168.1.50:5555"
	w = httptest.NewRecorder()
	handler.ServeHTTP(w, req)
	cookies := w.Result().Cookies()
	if w.Code != 200 || len(cookies) != 1 || !cookies[0].HttpOnly {
		t.Fatalf("pair: %d %v", w.Code, cookies)
	}
	req = httptest.NewRequest("GET", "/api/state", nil)
	req.RemoteAddr = "192.168.1.50:5555"
	req.AddCookie(cookies[0])
	w = httptest.NewRecorder()
	handler.ServeHTTP(w, req)
	if w.Code != 200 {
		t.Fatalf("paired phone got %d", w.Code)
	}
}

// TestRealEngine drives the real C++ engine with its null driver when
// STEMLIVE_ENGINE points at the binary.
func TestRealEngine(t *testing.T) {
	bin := os.Getenv("STEMLIVE_ENGINE")
	if bin == "" {
		t.Skip("set STEMLIVE_ENGINE to the stemlive-engine binary to run this")
	}
	tmp, _ := os.MkdirTemp("", "slr")
	defer os.RemoveAll(tmp)
	src := filepath.Join(tmp, "src")
	makeStems(t, src, "vocals", "drums", "bass", "piano", "guitar", "other", "click")
	data := filepath.Join(tmp, "data")
	lib, _ := NewLibrary(data)
	song, err := lib.Import(src, ImportOptions{Name: "Real"})
	if err != nil {
		t.Fatal(err)
	}
	sock := filepath.Join(tmp, "e.sock")
	cmd := exec.Command(bin, "--null", "--socket", sock)
	if err := cmd.Start(); err != nil {
		t.Fatal(err)
	}
	defer func() { cmd.Process.Kill(); cmd.Wait() }()
	pair, _ := NewPairing(data)
	eng := NewEngineClient(sock)
	svc := NewService(data, lib, eng, pair)
	stop := make(chan struct{})
	defer close(stop)
	go eng.Run()
	go svc.Run(stop)
	defer eng.Close()
	waitFor(t, "engine", func() bool { _, ok := svc.Status(); return ok })
	if err := svc.Command(Command{Op: "song", Song: song.ID}); err != nil {
		t.Fatal(err)
	}
	waitFor(t, "load", func() bool { st, _ := svc.Status(); return st.Song == song.ID && !svc.State()["loading"].(bool) })
	for _, c := range []Command{{Op: "gain", Track: "drums", Value: 0.25}, {Op: "loop", Start: 0.5, End: 1.5, Enabled: true}, {Op: "play"}} {
		if err := svc.Command(c); err != nil {
			t.Fatalf("%s: %v", c.Op, err)
		}
	}
	waitFor(t, "looping", func() bool {
		st, _ := svc.Status()
		return st.Playing && st.Position > 0.5 && st.Position < 1.5 && st.Loop.Enabled
	})
}

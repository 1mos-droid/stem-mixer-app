// stemlive-service is the local service for Stem Studio Live. It serves
// the phone remote over the local network, keeps the song library and
// passes commands to the C++ audio engine over its Unix socket.
package main

import (
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"flag"
	"fmt"
	"io"
	"log"
	"net"
	"net/http"
	"os"
	"os/exec"
	"os/signal"
	"path/filepath"
	"strings"
	"syscall"
	"time"
)

func defaultDataDir() string {
	if d := os.Getenv("XDG_DATA_HOME"); d != "" {
		return filepath.Join(d, "stemlive")
	}
	home, _ := os.UserHomeDir()
	return filepath.Join(home, ".local", "share", "stemlive")
}

func defaultSocket() string {
	if d := os.Getenv("XDG_RUNTIME_DIR"); d != "" {
		return filepath.Join(d, "stemlive", "engine.sock")
	}
	return filepath.Join(os.TempDir(), "stemlive", "engine.sock")
}

func usage() {
	fmt.Fprintf(os.Stderr, `stemlive-service - Stem Studio Live local service

usage:
  stemlive-service serve  [flags]                 run the service (default)
  stemlive-service import [flags] DIR             add a folder of WAV stems as a song
  stemlive-service queue  [flags] FILE...         copy audio into the inbox and queue it for separation
  stemlive-service forget-phones [--data DIR]     unpair every phone

Run "stemlive-service CMD -h" for the flags of a command.
`)
}

func main() {
	log.SetFlags(log.LstdFlags)
	args := os.Args[1:]
	cmd := "serve"
	if len(args) > 0 && !strings.HasPrefix(args[0], "-") {
		cmd, args = args[0], args[1:]
	}
	var err error
	switch cmd {
	case "serve":
		err = runServe(args)
	case "import":
		err = runImport(args)
	case "queue":
		err = runQueue(args)
	case "forget-phones":
		err = runForget(args)
	case "help":
		usage()
	default:
		usage()
		os.Exit(2)
	}
	if err != nil {
		fmt.Fprintln(os.Stderr, "stemlive-service:", err)
		os.Exit(1)
	}
}

func runImport(args []string) error {
	fs := flag.NewFlagSet("import", flag.ExitOnError)
	data := fs.String("data", defaultDataDir(), "data folder")
	name := fs.String("name", "", "song name (default: folder name)")
	bpm := fs.Float64("bpm", 0, "make a click track at this tempo if the folder has no click.wav")
	bpb := fs.Int("beats-per-bar", 4, "beats per bar for the generated click")
	offset := fs.Float64("offset", 0, "seconds before the first beat, for the generated click")
	fs.Parse(args)
	if fs.NArg() != 1 {
		return errors.New("usage: stemlive-service import [--name N] [--bpm B] DIR")
	}
	lib, err := NewLibrary(*data)
	if err != nil {
		return err
	}
	s, err := lib.Import(fs.Arg(0), ImportOptions{Name: *name, BPM: *bpm, BeatsPerBar: *bpb, Offset: *offset})
	if err != nil {
		return err
	}
	fmt.Printf("imported %q as %s with tracks %s\n", s.Name, s.ID, strings.Join(s.Tracks, ", "))
	return nil
}

func runForget(args []string) error {
	fs := flag.NewFlagSet("forget-phones", flag.ExitOnError)
	data := fs.String("data", defaultDataDir(), "data folder")
	fs.Parse(args)
	p, err := NewPairing(*data)
	if err != nil {
		return err
	}
	return p.Forget()
}

type serveFlags struct {
	data, listen, socket, engineBin, engineArgs string
}

func runServe(args []string) error {
	fs := flag.NewFlagSet("serve", flag.ExitOnError)
	var f serveFlags
	fs.StringVar(&f.data, "data", defaultDataDir(), "data folder (songs, settings, paired phones)")
	fs.StringVar(&f.listen, "listen", ":8765", "address for the phone remote")
	fs.StringVar(&f.socket, "engine-socket", defaultSocket(), "the engine's control socket")
	fs.StringVar(&f.engineBin, "engine", "", "path to stemlive-engine; if set, the service starts it and restarts it if it exits")
	fs.StringVar(&f.engineArgs, "engine-args", "", "extra engine flags, e.g. \"--device Scarlett --frames 256 --input-channels 2\"")
	registerServeExtras(fs)
	fs.Parse(args)

	if err := os.MkdirAll(f.data, 0o755); err != nil {
		return err
	}
	if _, port, err := net.SplitHostPort(f.listen); err == nil {
		listenPort = port
	}
	lib, err := NewLibrary(f.data)
	if err != nil {
		return err
	}
	pair, err := NewPairing(f.data)
	if err != nil {
		return err
	}
	eng := NewEngineClient(f.socket)
	svc := NewService(f.data, lib, eng, pair)
	stop := make(chan struct{})
	ctx, cancel := signal.NotifyContext(context.Background(), os.Interrupt, syscall.SIGTERM)
	defer cancel()

	var sup *Supervisor
	if f.engineBin != "" {
		sup = &Supervisor{Bin: f.engineBin, Args: append(strings.Fields(f.engineArgs), "--socket", f.socket),
			LogPath: filepath.Join(f.data, "logs", "engine.log")}
		go sup.Run(ctx)
	}
	if err := startServeExtras(ctx, f, svc, lib, eng); err != nil {
		return err
	}
	go eng.Run()
	go svc.Run(stop)

	srv := &http.Server{Addr: f.listen, Handler: (&Server{svc: svc, pair: pair}).Handler(),
		ReadHeaderTimeout: 10 * time.Second}
	ln, err := net.Listen("tcp", f.listen)
	if err != nil {
		return err
	}
	code, _ := pair.Code()
	log.Printf("phone remote: open one of these on your phone (same Wi-Fi):")
	for _, a := range lanAddresses() {
		log.Printf("    http://%s", a)
	}
	log.Printf("pairing code: %s   (always current at http://localhost:%s/pair-code)", code, listenPort)
	go func() {
		<-ctx.Done()
		sctx, c := context.WithTimeout(context.Background(), 3*time.Second)
		defer c()
		srv.Shutdown(sctx)
	}()
	err = srv.Serve(ln)
	close(stop)
	eng.Close()
	if sup != nil {
		sup.Wait()
	}
	if errors.Is(err, http.ErrServerClosed) {
		return nil
	}
	return err
}

// Supervisor runs the engine and starts it again if it exits.
type Supervisor struct {
	Bin     string
	Args    []string
	LogPath string
	done    chan struct{}
}

func (s *Supervisor) Run(ctx context.Context) {
	s.done = make(chan struct{})
	defer close(s.done)
	os.MkdirAll(filepath.Dir(s.LogPath), 0o755)
	backoff := time.Second
	for ctx.Err() == nil {
		lf, _ := os.OpenFile(s.LogPath, os.O_CREATE|os.O_APPEND|os.O_WRONLY, 0o644)
		cmd := exec.Command(s.Bin, s.Args...)
		cmd.Stdout, cmd.Stderr = lf, lf
		start := time.Now()
		log.Printf("starting engine: %s %s", s.Bin, strings.Join(s.Args, " "))
		if err := cmd.Start(); err != nil {
			log.Printf("engine did not start: %v", err)
		} else {
			exited := make(chan error, 1)
			go func() { exited <- cmd.Wait() }()
			select {
			case err := <-exited:
				log.Printf("engine exited: %v (log: %s)", err, s.LogPath)
			case <-ctx.Done():
				cmd.Process.Signal(syscall.SIGTERM) // the engine finishes any take first
				select {
				case <-exited:
				case <-time.After(10 * time.Second):
					cmd.Process.Kill()
					<-exited
				}
			}
		}
		if lf != nil {
			lf.Close()
		}
		if time.Since(start) > 30*time.Second {
			backoff = time.Second
		}
		select {
		case <-ctx.Done():
		case <-time.After(backoff):
		}
		if backoff < 30*time.Second {
			backoff *= 2
		}
	}
}

func (s *Supervisor) Wait() {
	if s.done != nil {
		<-s.done
	}
}

// runQueue copies audio files into the inbox and asks the running service
// (over loopback, which needs no pairing) to queue them.
func runQueue(args []string) error {
	fs := flag.NewFlagSet("queue", flag.ExitOnError)
	data := fs.String("data", defaultDataDir(), "data folder")
	addr := fs.String("service", "http://127.0.0.1:8765", "the running service")
	fs.Parse(args)
	if fs.NArg() == 0 {
		return errors.New("give one or more audio files")
	}
	inbox := filepath.Join(*data, "inbox")
	if err := os.MkdirAll(inbox, 0o755); err != nil {
		return err
	}
	for _, src := range fs.Args() {
		name := filepath.Base(src)
		dst := filepath.Join(inbox, name)
		if _, err := os.Stat(dst); os.IsNotExist(err) {
			if err := copyFile(src, dst); err != nil {
				return err
			}
		}
		body, _ := json.Marshal(Command{Op: "job_add", Name: name})
		resp, err := http.Post(strings.TrimRight(*addr, "/")+"/api/cmd", "application/json", bytes.NewReader(body))
		if err != nil {
			fmt.Printf("%s is in the inbox; the service isn't running, so queue it from the phone later\n", name)
			continue
		}
		msg, _ := io.ReadAll(resp.Body)
		resp.Body.Close()
		var reply struct {
			OK    bool   `json:"ok"`
			Error string `json:"error"`
		}
		if json.Unmarshal(msg, &reply) != nil || !reply.OK {
			if reply.Error == "" {
				reply.Error = strings.TrimSpace(string(msg))
			}
			return fmt.Errorf("%s: %s", name, reply.Error)
		}
		fmt.Printf("queued %s\n", name)
	}
	return nil
}

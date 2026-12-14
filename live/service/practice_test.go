package main

import (
	"os"
	"path/filepath"
	"strings"
	"testing"
)

// A stand-in for stemlive-stretch: copies the inputs, or fails on demand.
const fakeStretch = `#!/bin/sh
out=""; while [ $# -gt 0 ]; do case "$1" in --out) out="$2"; shift 2;; --speed|--rate) shift 2;; *=*) n="${1%%=*}"; p="${1#*=}"; [ -n "$FAIL" ] && { echo boom >&2; exit 3; }; cp "$p" "$out/$n.wav"; echo "progress 0.50"; shift;; *) shift;; esac; done
echo "progress 1.00"
`

func TestPracticePublishesOnlyCompleteVersions(t *testing.T) {
	h := newHarness(t)
	bin := filepath.Join(h.tmp, "fake-stretch")
	os.WriteFile(bin, []byte(fakeStretch), 0o755)
	p := NewPractice(h.svc, h.lib, bin, 0.75, false)
	h.svc.AddExtension(p)
	stop := make(chan struct{})
	defer close(stop)
	// A leftover from a crash is cleaned up and never shown as a version.
	os.MkdirAll(filepath.Join(h.lib.SongDir(h.song.ID), "versions", ".tmp-practice75-old"), 0o755)
	go p.Run(stop)

	os.Setenv("FAIL", "1")
	if err := p.Enqueue(h.song.ID, true); err != nil {
		t.Fatal(err)
	}
	waitFor(t, "failure", func() bool {
		p.mu.Lock()
		defer p.mu.Unlock()
		j := p.jobs[h.song.ID]
		return j != nil && j.State == "failed"
	})
	if h.lib.HasVersion(h.song.ID, "practice75") {
		t.Fatal("a failed job published a version")
	}
	if got := strings.Join(h.lib.Versions(h.song.ID), ","); got != "normal" {
		t.Fatalf("versions after failure: %s", got)
	}
	os.Unsetenv("FAIL")
	if err := p.Enqueue(h.song.ID, true); err != nil {
		t.Fatal(err)
	}
	waitFor(t, "ready", func() bool { return h.lib.HasVersion(h.song.ID, "practice75") })
	if s := h.lib.TimeScale(h.song.ID, "practice75"); s < 1.333 || s > 1.334 {
		t.Fatalf("time scale %v", s)
	}
	if left, _ := filepath.Glob(filepath.Join(h.lib.SongDir(h.song.ID), "versions", ".tmp-*")); len(left) != 0 {
		t.Fatalf("temporary folders left: %v", left)
	}
	// Switching versions keeps the same song loaded (the engine keeps the place).
	if err := h.svc.Command(Command{Op: "song", Song: h.song.ID}); err != nil {
		t.Fatal(err)
	}
	waitFor(t, "load", func() bool { st, _ := h.svc.Status(); return st.Song == h.song.ID && !h.svc.State()["loading"].(bool) })
	if err := h.svc.Command(Command{Op: "version", Version: "practice75"}); err != nil {
		t.Fatal(err)
	}
	waitFor(t, "practice loaded", func() bool { _, v, _ := h.svc.Current(); return v == "practice75" })
	last := h.fake.commands()
	var load string
	for _, c := range last {
		if strings.HasPrefix(c, "load\t") {
			load = c
		}
	}
	if !strings.Contains(load, "\tpractice75\t1.333333") || !strings.Contains(load, "versions/practice75/drums.wav") {
		t.Fatalf("practice load command: %q", load)
	}
}

func TestRecorderLatencyChoice(t *testing.T) {
	tmp := t.TempDir()
	r := &Recorder{latencyFile: filepath.Join(tmp, "latency.json")}
	var st EngineStatus
	st.Device.Name, st.Device.HostAPI, st.Device.Rate, st.Device.FramesPerBuffer = "Scarlett 2i2", "ALSA", 48000, 128
	if f, src, warn, _ := r.latency(st); f != 0 || src != "none" || warn == "" {
		t.Fatalf("no file: %d %s %q", f, src, warn)
	}
	os.WriteFile(r.latencyFile, []byte(`{"round_trip_frames":397,"round_trip_ms":8.27,"device":"Scarlett 2i2","host_api":"ALSA","rate":48000,"frames_per_buffer":128}`), 0o644)
	if f, src, warn, _ := r.latency(st); f != 397 || src != "measured" || warn != "" {
		t.Fatalf("matching: %d %s %q", f, src, warn)
	}
	st.Device.FramesPerBuffer = 256
	if f, src, warn, _ := r.latency(st); f != 397 || src != "measured-other-settings" || !strings.Contains(warn, "buffer 128 frames, now 256") {
		t.Fatalf("mismatch: %d %s %q", f, src, warn)
	}
}

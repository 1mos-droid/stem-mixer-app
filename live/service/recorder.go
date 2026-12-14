package main

import (
	"encoding/json"
	"errors"
	"fmt"
	"log"
	"os"
	"os/exec"
	"path/filepath"
	"sort"
	"strconv"
	"strings"
	"sync"
	"time"
)

// Recorder starts and stops takes in the engine. The engine records the
// interface input on the same clock as playback and removes the measured
// round-trip delay, so a take lines up with what you heard.
type Recorder struct {
	svc          *Service
	takesDir     string
	inputChannel int // 1-based, as printed on the interface
	inputCount   int
	latencyFile  string
	toolsBin     string

	mu       sync.Mutex
	takes    map[string][]TakeInfo // by song
	lastWarn string
}

type LatencyMeasurement struct {
	RoundTripFrames int64   `json:"round_trip_frames"`
	RoundTripMs     float64 `json:"round_trip_ms"`
	Device          string  `json:"device"`
	HostAPI         string  `json:"host_api"`
	Rate            int     `json:"rate"`
	FramesPerBuffer int     `json:"frames_per_buffer"`
	MeasuredAt      string  `json:"measured_at"`
}

type TakeInfo struct {
	Name          string  `json:"name"`
	Path          string  `json:"path"`
	Seconds       float64 `json:"seconds"`
	Complete      bool    `json:"complete"`
	LatencyMs     float64 `json:"latency_ms"`
	LatencySource string  `json:"latency_source"`
	GapFrames     int64   `json:"gap_frames"`
	Passes        int     `json:"passes"`
	Version       string  `json:"version"`
}

func NewRecorder(svc *Service, takesDir string, inputChannel, inputCount int, latencyFile, toolsBin string) *Recorder {
	return &Recorder{svc: svc, takesDir: takesDir, inputChannel: inputChannel, inputCount: inputCount,
		latencyFile: latencyFile, toolsBin: toolsBin, takes: map[string][]TakeInfo{}}
}

func (r *Recorder) Name() string { return "recorder" }

// latency picks the delay to compensate and explains any doubt about it.
func (r *Recorder) latency(st EngineStatus) (frames int64, source, warning string, m *LatencyMeasurement) {
	b, err := os.ReadFile(r.latencyFile)
	if err != nil {
		return 0, "none", "Latency hasn't been measured, so takes will be early by the round-trip delay. Run stemlive-engine --measure-latency with a loopback cable.", nil
	}
	var lm LatencyMeasurement
	if json.Unmarshal(b, &lm) != nil || lm.RoundTripFrames <= 0 {
		return 0, "none", "The latency file can't be read; measure latency again.", nil
	}
	var diffs []string
	if lm.Rate != st.Device.Rate {
		diffs = append(diffs, fmt.Sprintf("rate %d Hz, now %d Hz", lm.Rate, st.Device.Rate))
	}
	if lm.FramesPerBuffer != st.Device.FramesPerBuffer {
		diffs = append(diffs, fmt.Sprintf("buffer %d frames, now %d", lm.FramesPerBuffer, st.Device.FramesPerBuffer))
	}
	if lm.Device != st.Device.Name {
		diffs = append(diffs, fmt.Sprintf("device %q, now %q", lm.Device, st.Device.Name))
	}
	if lm.HostAPI != st.Device.HostAPI {
		diffs = append(diffs, fmt.Sprintf("host API %s, now %s", lm.HostAPI, st.Device.HostAPI))
	}
	if len(diffs) > 0 {
		return lm.RoundTripFrames, "measured-other-settings",
			"Latency was measured with different settings (" + strings.Join(diffs, "; ") + "). Measure again for exact alignment.", &lm
	}
	return lm.RoundTripFrames, "measured", "", &lm
}

func (r *Recorder) State() any {
	st, ok := r.svc.Status()
	cur, version, haveSong := r.svc.Current()
	out := map[string]any{
		"input_channel": r.inputChannel,
		"input_count":   r.inputCount,
		"monitor_note":  "Use your interface's direct monitoring to hear yourself with no delay. Hearing the input through the laptop adds the round-trip delay.",
	}
	if !ok {
		out["available"] = false
		return out
	}
	frames, source, warning, lm := r.latency(st)
	lat := map[string]any{"frames": frames, "source": source, "warning": warning}
	if lm != nil {
		lat["ms"] = lm.RoundTripMs
		lat["measured_at"] = lm.MeasuredAt
	}
	out["latency"] = lat
	need := r.inputChannel - 1 + r.inputCount
	out["available"] = st.Device.InputChannels >= need
	if st.Device.InputChannels < need {
		out["unavailable_reason"] = fmt.Sprintf("The engine has %d input channel(s) open; start it with --input-channels %d or more to record input %d.",
			st.Device.InputChannels, need, r.inputChannel)
	}
	out["active"] = st.Recording.Active
	out["monitor"] = st.Monitor
	if haveSong {
		out["takes"] = r.listTakes(cur.ID)
		out["version"] = version
	}
	return out
}

func (r *Recorder) Command(c Command) (bool, error) {
	switch c.Op {
	case "rec_start":
		return true, r.start()
	case "rec_stop":
		return true, r.svc.eng.Send("rec_stop")
	case "rec_monitor":
		return true, r.svc.eng.Send("monitor", ftoa(clamp(c.Value, 0, 1)))
	}
	return false, nil
}

func (r *Recorder) start() error {
	st, ok := r.svc.Status()
	if !ok {
		return errNotConnected
	}
	cur, version, haveSong := r.svc.Current()
	if !haveSong {
		return errors.New("load a song before recording")
	}
	if st.Recording.Active {
		return errors.New("already recording")
	}
	need := r.inputChannel - 1 + r.inputCount
	if st.Device.InputChannels < need {
		return fmt.Errorf("the engine has %d input channel(s) open; start it with --input-channels %d", st.Device.InputChannels, need)
	}
	frames, source, warning, _ := r.latency(st)
	dir := filepath.Join(r.takesDir, cur.ID)
	if err := os.MkdirAll(dir, 0o755); err != nil {
		return err
	}
	name := time.Now().Format("20060102-150405") + "-" + version
	path := filepath.Join(dir, name+".wav")
	if err := r.svc.eng.Send("rec_start", path, strconv.Itoa(r.inputChannel-1), strconv.Itoa(r.inputCount),
		strconv.FormatInt(frames, 10), source); err != nil {
		return err
	}
	if warning != "" {
		r.svc.setNotice("warn", "Recording. %s", warning)
	}
	return nil
}

// EngineEvent exports each finished take as song-aligned passes.
func (r *Recorder) EngineEvent(ev map[string]any) {
	if ev["event"] != "record_finished" {
		return
	}
	path, _ := ev["path"].(string)
	clean, _ := ev["clean"].(bool)
	gaps, _ := ev["gap_frames"].(float64)
	msg := fmt.Sprintf("Take saved: %s", filepath.Base(path))
	level := "info"
	if !clean || gaps > 0 {
		msg += fmt.Sprintf(" (the disk fell behind; %.0f frames were filled with silence)", gaps)
		level = "warn"
	}
	r.svc.setNotice(level, "%s", msg)
	if r.toolsBin != "" && path != "" {
		go func() {
			outDir := strings.TrimSuffix(path, ".wav") + "-passes"
			os.MkdirAll(outDir, 0o755)
			cmd := exec.Command(r.toolsBin, "export-take", path, "--sidecar", strings.TrimSuffix(path, ".wav")+".json", "--out-dir", outDir)
			if out, err := cmd.CombinedOutput(); err != nil {
				log.Printf("exporting %s: %v: %s", path, err, out)
			}
		}()
	}
}

func (r *Recorder) listTakes(song string) []TakeInfo {
	files, _ := filepath.Glob(filepath.Join(r.takesDir, song, "*.json"))
	var out []TakeInfo
	for _, f := range files {
		var sc struct {
			Rate          float64 `json:"rate"`
			Frames        float64 `json:"frames"`
			Complete      bool    `json:"complete"`
			LatencyMs     float64 `json:"latency_ms"`
			LatencySource string  `json:"latency_source"`
			GapFrames     int64   `json:"gap_frames"`
			Segments      []struct {
				Playing bool `json:"playing"`
			} `json:"segments"`
		}
		b, err := os.ReadFile(f)
		if err != nil || json.Unmarshal(b, &sc) != nil || sc.Rate == 0 {
			continue
		}
		name := strings.TrimSuffix(filepath.Base(f), ".json")
		t := TakeInfo{Name: name, Path: strings.TrimSuffix(f, ".json") + ".wav", Seconds: sc.Frames / sc.Rate, Complete: sc.Complete,
			LatencyMs: sc.LatencyMs, LatencySource: sc.LatencySource, GapFrames: sc.GapFrames}
		if i := strings.LastIndex(name, "-"); i > 0 {
			t.Version = name[i+1:]
		}
		for _, s := range sc.Segments {
			if s.Playing {
				t.Passes++
			}
		}
		out = append(out, t)
	}
	sort.Slice(out, func(i, j int) bool { return out[i].Name > out[j].Name })
	if len(out) > 20 {
		out = out[:20]
	}
	return out
}

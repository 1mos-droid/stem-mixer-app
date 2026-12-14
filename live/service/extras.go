package main

import (
	"context"
	"flag"
	"os"
	"os/exec"
	"path/filepath"
)

var (
	flagStretch      string
	flagTools        string
	flagSpeed        float64
	flagAutoPractice bool
	flagInputChannel int
	flagInputCount   int
	flagLatencyFile  string
	flagTakes        string
)

func defaultLatencyFile() string {
	dir, err := os.UserConfigDir()
	if err != nil {
		dir = "."
	}
	return filepath.Join(dir, "stemlive", "latency.json")
}

func registerServeExtras(fs *flag.FlagSet) {
	fs.StringVar(&flagStretch, "stretch", "", "path to stemlive-stretch (default: next to --engine, or on PATH)")
	fs.StringVar(&flagTools, "tools", "", "path to stemlive-tools, used to export takes (default: next to --engine, or on PATH)")
	fs.Float64Var(&flagSpeed, "practice-speed", 0.75, "speed of the practice version")
	fs.BoolVar(&flagAutoPractice, "auto-practice", true, "prepare the practice version of the loaded song in the background")
	fs.IntVar(&flagInputChannel, "input", 1, "interface input to record, numbered from 1")
	fs.IntVar(&flagInputCount, "input-count", 1, "how many inputs to record from --input on (1 mono, 2 stereo)")
	fs.StringVar(&flagLatencyFile, "latency-file", defaultLatencyFile(), "round-trip latency measured by stemlive-engine --measure-latency")
	fs.StringVar(&flagTakes, "takes", "", "where takes are saved (default DATA/takes)")
}

// findHelper looks for a helper program next to the engine, then on PATH.
func findHelper(explicit, engineBin, name string) string {
	if explicit != "" {
		return explicit
	}
	if engineBin != "" {
		p := filepath.Join(filepath.Dir(engineBin), name)
		if st, err := os.Stat(p); err == nil && !st.IsDir() {
			return p
		}
	}
	if p, err := exec.LookPath(name); err == nil {
		return p
	}
	return ""
}

func startServeExtras(ctx context.Context, f serveFlags, svc *Service, lib *Library, eng *EngineClient) error {
	stretch := findHelper(flagStretch, f.engineBin, "stemlive-stretch")
	tools := findHelper(flagTools, f.engineBin, "stemlive-tools")
	p := NewPractice(svc, lib, stretch, flagSpeed, flagAutoPractice)
	svc.AddExtension(p)
	stop := make(chan struct{})
	go func() { <-ctx.Done(); close(stop) }()
	go p.Run(stop)
	takes := flagTakes
	if takes == "" {
		takes = filepath.Join(f.data, "takes")
	}
	svc.AddExtension(NewRecorder(svc, takes, flagInputChannel, flagInputCount, flagLatencyFile, tools))
	return nil
}

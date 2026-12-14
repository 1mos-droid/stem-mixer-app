package main

import (
	"context"
	"flag"
	"log"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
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
	flagSeparator    string
	flagMaxAttempts  int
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
	fs.StringVar(&flagSeparator, "separator", "", "separator command, run as CMD --out DIR FILE (default: python cloud_backend/separate_cli.py if found; \"off\" turns the queue off)")
	fs.IntVar(&flagMaxAttempts, "max-attempts", 3, "tries per separation job before it is marked failed")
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

	var sep []string
	switch flagSeparator {
	case "":
		sep = defaultSeparator()
	case "off":
	default:
		sep = strings.Fields(flagSeparator)
	}
	jobs, err := NewJobs(svc, lib, f.data, sep, flagMaxAttempts)
	if err != nil {
		return err
	}
	if len(sep) > 0 {
		log.Printf("separation queue: %s (inbox %s)", strings.Join(sep, " "), jobs.inbox)
	} else {
		log.Printf("separation queue is off: no separator found (see --separator)")
	}
	svc.AddExtension(jobs)
	go jobs.Run(stop)
	return nil
}

package main

import (
	"bufio"
	"encoding/json"
	"errors"
	"fmt"
	"log"
	"math"
	"os"
	"os/exec"
	"path/filepath"
	"strconv"
	"strings"
	"sync"
	"syscall"
	"time"
)

// Practice prepares slowed versions of songs in the background with
// stemlive-stretch. It writes into a temporary folder next to the song's
// other versions and renames it into place only when every stem is
// complete, so the engine only ever sees finished versions. It never
// touches the files of a version that is playing.
type Practice struct {
	svc   *Service
	lib   *Library
	bin   string
	speed float64
	auto  bool

	mu    sync.Mutex
	jobs  map[string]*practiceJob
	queue []string
	wake  chan struct{}
}

type practiceJob struct {
	State    string    `json:"state"` // queued, running, ready, failed
	Progress float64   `json:"progress"`
	Error    string    `json:"error,omitempty"`
	Started  time.Time `json:"started,omitempty"`
	Finished time.Time `json:"finished,omitempty"`
}

func NewPractice(svc *Service, lib *Library, bin string, speed float64, auto bool) *Practice {
	return &Practice{svc: svc, lib: lib, bin: bin, speed: speed, auto: auto, jobs: map[string]*practiceJob{}, wake: make(chan struct{}, 1)}
}

func (p *Practice) Version() string { return fmt.Sprintf("practice%d", int(math.Round(p.speed*100))) }
func (p *Practice) Name() string    { return "practice" }

func (p *Practice) State() any {
	p.mu.Lock()
	defer p.mu.Unlock()
	st := map[string]any{"version": p.Version(), "speed": p.speed, "available": p.bin != ""}
	if cur, _, ok := p.svc.Current(); ok {
		job := p.jobs[cur.ID]
		if p.lib.HasVersion(cur.ID, p.Version()) {
			job = &practiceJob{State: "ready", Progress: 1}
		}
		st["current"] = job
	}
	return st
}

func (p *Practice) Command(c Command) (bool, error) {
	if c.Op != "practice_prepare" {
		return false, nil
	}
	id := c.Song
	if id == "" {
		cur, _, ok := p.svc.Current()
		if !ok {
			return true, errors.New("no song is loaded")
		}
		id = cur.ID
	}
	return true, p.Enqueue(id, true)
}

// Enqueue adds a song; retry also requeues one that failed before.
func (p *Practice) Enqueue(id string, retry bool) error {
	if p.bin == "" {
		return errors.New("stemlive-stretch was not found, so practice versions can't be made (build it with Rubber Band installed)")
	}
	if p.lib.HasVersion(id, p.Version()) {
		return nil
	}
	p.mu.Lock()
	defer p.mu.Unlock()
	if j, ok := p.jobs[id]; ok && (j.State == "queued" || j.State == "running" || (j.State == "failed" && !retry)) {
		return nil
	}
	p.jobs[id] = &practiceJob{State: "queued"}
	p.queue = append(p.queue, id)
	p.svc.mu.Lock()
	p.svc.touch()
	p.svc.mu.Unlock()
	select {
	case p.wake <- struct{}{}:
	default:
	}
	return nil
}

// Run prepares one song at a time, and, with auto on, queues the song that
// is loaded if it has no practice version yet.
func (p *Practice) Run(stop <-chan struct{}) {
	p.cleanLeftovers()
	tick := time.NewTicker(2 * time.Second)
	defer tick.Stop()
	for {
		select {
		case <-stop:
			return
		case <-tick.C:
		case <-p.wake:
		}
		if p.auto && p.bin != "" {
			if cur, _, ok := p.svc.Current(); ok {
				_ = p.Enqueue(cur.ID, false)
			}
		}
		p.mu.Lock()
		if len(p.queue) == 0 {
			p.mu.Unlock()
			continue
		}
		id := p.queue[0]
		p.queue = p.queue[1:]
		job := p.jobs[id]
		job.State, job.Started, job.Progress, job.Error = "running", time.Now(), 0, ""
		p.mu.Unlock()
		err := p.prepare(id, job)
		p.mu.Lock()
		job.Finished = time.Now()
		if err != nil {
			job.State, job.Error = "failed", err.Error()
		} else {
			job.State, job.Progress = "ready", 1
		}
		p.mu.Unlock()
		if err != nil {
			p.svc.setNotice("error", "The %d%% practice version could not be made: %v", int(p.speed*100), err)
		} else {
			song, _ := p.lib.Get(id)
			p.svc.setNotice("info", "The %d%% practice version of %s is ready", int(p.speed*100), song.Name)
		}
		p.svc.refreshSongs()
	}
}

func (p *Practice) cleanLeftovers() {
	dirs, _ := filepath.Glob(filepath.Join(p.lib.dir, "*", "versions", ".tmp-*"))
	for _, d := range dirs {
		log.Printf("removing unfinished version folder %s", d)
		os.RemoveAll(d)
	}
}

func (p *Practice) prepare(id string, job *practiceJob) error {
	song, err := p.lib.Get(id)
	if err != nil {
		return err
	}
	paths, err := p.lib.TrackPaths(id, "normal", song.Tracks)
	if err != nil {
		return err
	}
	rate := 48000
	if st, ok := p.svc.Status(); ok && st.Device.Rate > 0 {
		rate = st.Device.Rate // match the device so the engine needn't resample
	}
	versions := filepath.Join(p.lib.SongDir(id), "versions")
	tmp, err := os.MkdirTemp(versions, ".tmp-"+p.Version()+"-")
	if err != nil {
		return err
	}
	defer os.RemoveAll(tmp) // gone after the rename; cleans up on failure
	args := []string{"--speed", strconv.FormatFloat(p.speed, 'f', -1, 64), "--rate", strconv.Itoa(rate), "--out", tmp}
	for i, t := range song.Tracks {
		args = append(args, t+"="+paths[i])
	}
	cmd := exec.Command(p.bin, args...)
	var stderr strings.Builder
	cmd.Stderr = &stderr
	out, _ := cmd.StdoutPipe()
	if err := cmd.Start(); err != nil {
		return err
	}
	// Lower priority so the audio engine always wins the CPU.
	_ = syscall.Setpriority(syscall.PRIO_PROCESS, cmd.Process.Pid, 15)
	sc := bufio.NewScanner(out)
	for sc.Scan() {
		if f := strings.Fields(sc.Text()); len(f) == 2 && f[0] == "progress" {
			if v, err := strconv.ParseFloat(f[1], 64); err == nil {
				p.mu.Lock()
				job.Progress = v
				p.mu.Unlock()
				p.svc.mu.Lock()
				p.svc.touch()
				p.svc.mu.Unlock()
			}
		}
	}
	if err := cmd.Wait(); err != nil {
		return fmt.Errorf("%v: %s", err, strings.TrimSpace(stderr.String()))
	}
	// Every stem must be there and the same length before it is published.
	var frames int64 = -1
	for _, t := range song.Tracks {
		info, err := readWavInfo(filepath.Join(tmp, t+".wav"))
		if err != nil {
			return fmt.Errorf("%s.wav: %v", t, err)
		}
		if frames >= 0 && info.Frames() != frames {
			return fmt.Errorf("stems came out with different lengths")
		}
		frames = info.Frames()
	}
	b, _ := json.MarshalIndent(VersionInfo{TimeScale: 1 / p.speed, Speed: p.speed, Made: time.Now().UTC().Format(time.RFC3339)}, "", "  ")
	if err := writeFileAtomic(filepath.Join(tmp, "version.json"), b); err != nil {
		return err
	}
	final := filepath.Join(versions, p.Version())
	if _, err := os.Stat(final); err == nil {
		return nil // made by someone else meanwhile; keep theirs
	}
	return os.Rename(tmp, final)
}

package main

import (
	"bufio"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"log"
	"os"
	"os/exec"
	"path/filepath"
	"regexp"
	"sort"
	"strconv"
	"strings"
	"sync"
	"syscall"
	"time"
)

// Jobs runs the optional separation workers. Songs to separate are queued
// here; one at a time is handed to the existing Python engine (Demucs, via
// cloud_backend/separate_cli.py) as a separate low-priority process.
//
// The rules that keep the session safe:
//   - every attempt writes into its own fresh folder under DATA/jobs/work;
//   - a job is published only when all six stems are there, readable and the
//     same length, and it is published by one rename into a new song folder;
//   - a song records the job that made it, so a job never publishes twice,
//     even if the service stops between the rename and saving the queue;
//   - nothing here touches the folder of a song that is loaded or playing;
//   - an attempt that is interrupted (worker killed, crash, service
//     restarted) is retried with a growing pause, up to --max-attempts.
type Jobs struct {
	svc       *Service
	lib       *Library
	dir       string   // DATA/jobs
	inbox     string   // DATA/inbox
	command   []string // separator command, before "--out DIR INPUT"
	maxTries  int
	baseDelay time.Duration

	mu      sync.Mutex
	list    []*Job
	running *exec.Cmd
	runID   string
	wake    chan struct{}
}

type Job struct {
	ID       string    `json:"id"`
	Name     string    `json:"name"`
	Source   string    `json:"source"`
	State    string    `json:"state"` // queued, running, retrying, done, failed, cancelled
	Attempts int       `json:"attempts"`
	Progress float64   `json:"progress"`
	Error    string    `json:"error,omitempty"`
	Song     string    `json:"song,omitempty"`
	Added    time.Time `json:"added"`
	Updated  time.Time `json:"updated"`
	NextTry  time.Time `json:"next_try,omitempty"`
}

var requiredStems = []string{"vocals", "drums", "bass", "piano", "guitar", "other"}

var audioExt = map[string]bool{".mp3": true, ".wav": true, ".flac": true, ".ogg": true, ".m4a": true, ".aac": true, ".opus": true}

func NewJobs(svc *Service, lib *Library, dataDir string, command []string, maxTries int) (*Jobs, error) {
	j := &Jobs{svc: svc, lib: lib, dir: filepath.Join(dataDir, "jobs"), inbox: filepath.Join(dataDir, "inbox"),
		command: command, maxTries: maxTries, baseDelay: 5 * time.Second, wake: make(chan struct{}, 1)}
	if j.maxTries < 1 {
		j.maxTries = 1
	}
	for _, d := range []string{j.dir, j.inbox, filepath.Join(j.dir, "work"), filepath.Join(j.dir, "logs")} {
		if err := os.MkdirAll(d, 0o755); err != nil {
			return nil, err
		}
	}
	b, err := os.ReadFile(filepath.Join(j.dir, "jobs.json"))
	if err == nil {
		if err := json.Unmarshal(b, &j.list); err != nil {
			return nil, fmt.Errorf("jobs.json: %v", err)
		}
	} else if !os.IsNotExist(err) {
		return nil, err
	}
	// A job that was running when the service stopped was interrupted.
	for _, job := range j.list {
		if job.State == "running" {
			j.interruptedLocked(job, "the service stopped while it was running")
		}
	}
	// Folders of earlier attempts are never reused.
	left, _ := filepath.Glob(filepath.Join(j.dir, "work", "*"))
	for _, d := range left {
		log.Printf("removing unfinished separation folder %s", d)
		os.RemoveAll(d)
	}
	j.saveLocked()
	return j, nil
}

func (j *Jobs) Name() string { return "jobs" }

func (j *Jobs) State() any {
	j.mu.Lock()
	defer j.mu.Unlock()
	queued := map[string]bool{}
	list := make([]Job, 0, len(j.list))
	for _, job := range j.list {
		list = append(list, *job)
		if job.State != "done" && job.State != "cancelled" {
			queued[filepath.Base(job.Source)] = true
		}
	}
	var inbox []map[string]any
	for _, n := range j.inboxFiles() {
		inbox = append(inbox, map[string]any{"name": n, "queued": queued[n]})
	}
	return map[string]any{"available": len(j.command) > 0, "inbox": inbox, "list": list,
		"inbox_dir": j.inbox, "max_attempts": j.maxTries}
}

func (j *Jobs) inboxFiles() []string {
	ents, _ := os.ReadDir(j.inbox)
	var out []string
	for _, e := range ents {
		if !e.IsDir() && audioExt[strings.ToLower(filepath.Ext(e.Name()))] && !strings.HasPrefix(e.Name(), ".") {
			out = append(out, e.Name())
		}
	}
	sort.Strings(out)
	return out
}

func (j *Jobs) Command(c Command) (bool, error) {
	switch c.Op {
	case "job_add":
		_, err := j.Add(c.Name)
		return true, err
	case "job_retry":
		return true, j.Retry(c.Name)
	case "job_cancel":
		return true, j.Cancel(c.Name)
	case "job_clear":
		j.Clear()
		return true, nil
	}
	return false, nil
}

// Add queues a file from the inbox (by name) or an absolute path.
func (j *Jobs) Add(name string) (*Job, error) {
	if len(j.command) == 0 {
		return nil, errors.New("no separator is set up; see live/service/README.md, \"Separation queue\"")
	}
	src := name
	if !filepath.IsAbs(src) {
		if name == "" || strings.ContainsAny(name, `/\`) || strings.HasPrefix(name, ".") {
			return nil, errors.New("pick a file from the inbox")
		}
		src = filepath.Join(j.inbox, name)
	}
	if st, err := os.Stat(src); err != nil || st.IsDir() {
		return nil, fmt.Errorf("%s is not a file", name)
	}
	if !audioExt[strings.ToLower(filepath.Ext(src))] {
		return nil, fmt.Errorf("%s is not an audio file Demucs can read", filepath.Base(src))
	}
	j.mu.Lock()
	defer j.mu.Unlock()
	for _, job := range j.list {
		if job.Source == src && job.State != "done" && job.State != "cancelled" {
			return job, nil // already queued
		}
	}
	now := time.Now().UTC()
	job := &Job{ID: now.Format("20060102-150405.000"), Name: strings.TrimSuffix(filepath.Base(src), filepath.Ext(src)),
		Source: src, State: "queued", Added: now, Updated: now}
	job.ID = strings.ReplaceAll(job.ID, ".", "-")
	j.list = append(j.list, job)
	j.saveLocked()
	j.kick()
	return job, nil
}

func (j *Jobs) find(id string) *Job {
	for _, job := range j.list {
		if job.ID == id {
			return job
		}
	}
	return nil
}

func (j *Jobs) Retry(id string) error {
	j.mu.Lock()
	defer j.mu.Unlock()
	job := j.find(id)
	if job == nil {
		return errors.New("no such job")
	}
	if job.State != "failed" && job.State != "cancelled" && job.State != "retrying" {
		return nil
	}
	job.State, job.Attempts, job.Error, job.NextTry, job.Updated = "queued", 0, "", time.Time{}, time.Now().UTC()
	j.saveLocked()
	j.kick()
	return nil
}

func (j *Jobs) Cancel(id string) error {
	j.mu.Lock()
	defer j.mu.Unlock()
	job := j.find(id)
	if job == nil {
		return errors.New("no such job")
	}
	switch job.State {
	case "queued", "retrying":
		job.State = "cancelled"
	case "running":
		job.State = "cancelled" // the worker sees this when the process ends
		if j.running != nil && j.runID == id && j.running.Process != nil {
			_ = syscall.Kill(-j.running.Process.Pid, syscall.SIGTERM)
		}
	default:
		return nil
	}
	job.Updated = time.Now().UTC()
	j.saveLocked()
	return nil
}

// Clear drops finished, failed and cancelled jobs from the list. Songs and
// inbox files stay.
func (j *Jobs) Clear() {
	j.mu.Lock()
	defer j.mu.Unlock()
	var keep []*Job
	for _, job := range j.list {
		if job.State == "queued" || job.State == "running" || job.State == "retrying" {
			keep = append(keep, job)
		}
	}
	j.list = keep
	j.saveLocked()
}

func (j *Jobs) kick() {
	select {
	case j.wake <- struct{}{}:
	default:
	}
	j.svc.mu.Lock()
	j.svc.touch()
	j.svc.mu.Unlock()
}

func (j *Jobs) saveLocked() {
	b, _ := json.MarshalIndent(j.list, "", "  ")
	if err := writeFileAtomic(filepath.Join(j.dir, "jobs.json"), b); err != nil {
		log.Printf("saving jobs.json: %v", err)
	}
}

// interruptedLocked counts a lost attempt and schedules the next one.
func (j *Jobs) interruptedLocked(job *Job, why string) {
	job.Error = why
	job.Updated = time.Now().UTC()
	if job.Attempts >= j.maxTries {
		job.State = "failed"
		return
	}
	job.State = "retrying"
	delay := j.baseDelay << uint(max(0, job.Attempts-1))
	if delay > 2*time.Minute {
		delay = 2 * time.Minute
	}
	job.NextTry = time.Now().Add(delay).UTC()
}

// next returns the first job that may run now.
func (j *Jobs) next() *Job {
	now := time.Now()
	for _, job := range j.list {
		if job.State == "queued" || (job.State == "retrying" && !now.Before(job.NextTry)) {
			return job
		}
	}
	return nil
}

func (j *Jobs) Run(stop <-chan struct{}) {
	tick := time.NewTicker(time.Second)
	defer tick.Stop()
	for {
		select {
		case <-stop:
			j.mu.Lock()
			if j.running != nil && j.running.Process != nil {
				_ = syscall.Kill(-j.running.Process.Pid, syscall.SIGTERM)
			}
			j.mu.Unlock()
			return
		case <-tick.C:
		case <-j.wake:
		}
		j.mu.Lock()
		job := j.next()
		if job == nil || len(j.command) == 0 {
			j.mu.Unlock()
			continue
		}
		job.State, job.Progress, job.Error, job.Updated = "running", 0, "", time.Now().UTC()
		job.Attempts++
		attempt := job.Attempts
		j.saveLocked()
		j.mu.Unlock()
		j.kick()

		song, err := j.attempt(job, attempt)

		j.mu.Lock()
		switch {
		case job.State == "cancelled":
			// left as cancelled; nothing was published unless the song exists
		case err == nil:
			job.State, job.Song, job.Progress, job.Error, job.Updated = "done", song.ID, 1, "", time.Now().UTC()
		default:
			j.interruptedLocked(job, err.Error())
		}
		state, attempts, jerr := job.State, job.Attempts, job.Error
		j.saveLocked()
		j.mu.Unlock()
		switch state {
		case "done":
			j.svc.setNotice("info", "%s is separated and in your song list", song.Name)
			j.svc.refreshSongs()
		case "retrying":
			j.svc.setNotice("warn", "Separating %s stopped (%s); trying again (attempt %d of %d)", job.Name, jerr, attempts+1, j.maxTries)
		case "failed":
			j.svc.setNotice("error", "Separating %s failed after %d attempts: %s", job.Name, attempts, jerr)
		}
		j.kick()
	}
}

// published finds a song an earlier attempt of this job already made.
func (j *Jobs) published(id string) (Song, bool) {
	for _, s := range j.lib.List() {
		if s.Job == id {
			return s, true
		}
	}
	return Song{}, false
}

var pctRE = regexp.MustCompile(`(\d{1,3})%\|`)

func (j *Jobs) attempt(job *Job, attempt int) (Song, error) {
	if s, ok := j.published(job.ID); ok {
		return s, nil
	}
	work := filepath.Join(j.dir, "work", fmt.Sprintf("%s-try%d", job.ID, attempt))
	os.RemoveAll(work)
	if err := os.MkdirAll(work, 0o755); err != nil {
		return Song{}, err
	}
	defer os.RemoveAll(work) // emptied by the publish; removed on failure

	logf, err := os.OpenFile(filepath.Join(j.dir, "logs", job.ID+".log"), os.O_CREATE|os.O_WRONLY|os.O_APPEND, 0o644)
	if err != nil {
		return Song{}, err
	}
	defer logf.Close()
	fmt.Fprintf(logf, "=== attempt %d at %s\n", attempt, time.Now().Format(time.RFC3339))

	args := append(append([]string{}, j.command[1:]...), "--out", work, job.Source)
	cmd := exec.Command(j.command[0], args...)
	cmd.SysProcAttr = workerProcAttr()
	cmd.Stdout = logf
	errPipe, _ := cmd.StderrPipe()
	j.mu.Lock()
	if job.State == "cancelled" {
		j.mu.Unlock()
		return Song{}, errors.New("cancelled")
	}
	if err := cmd.Start(); err != nil {
		j.mu.Unlock()
		return Song{}, err
	}
	j.running, j.runID = cmd, job.ID
	j.mu.Unlock()
	// Lower priority so the audio engine always wins the CPU.
	_ = syscall.Setpriority(syscall.PRIO_PROCESS, cmd.Process.Pid, 15)

	var tail []string
	sc := bufio.NewScanner(io.TeeReader(errPipe, logf))
	sc.Split(scanLinesOrCR)
	for sc.Scan() {
		line := strings.TrimSpace(sc.Text())
		if line == "" {
			continue
		}
		if m := pctRE.FindStringSubmatch(line); m != nil {
			if v, err := strconv.Atoi(m[1]); err == nil {
				j.mu.Lock()
				job.Progress = float64(v) / 100
				j.mu.Unlock()
				j.svc.mu.Lock()
				j.svc.touch()
				j.svc.mu.Unlock()
			}
			continue
		}
		tail = append(tail, line)
		if len(tail) > 3 {
			tail = tail[1:]
		}
	}
	werr := cmd.Wait()
	j.mu.Lock()
	j.running, j.runID = nil, ""
	cancelled := job.State == "cancelled"
	j.mu.Unlock()
	if cancelled {
		return Song{}, errors.New("cancelled")
	}
	if werr != nil {
		msg := werr.Error()
		if ee, ok := werr.(*exec.ExitError); ok {
			if ws, ok := ee.Sys().(syscall.WaitStatus); ok && ws.Signaled() {
				msg = "the worker was stopped (" + ws.Signal().String() + ")"
			}
		}
		if len(tail) > 0 {
			msg += ": " + tail[len(tail)-1]
		}
		return Song{}, errors.New(msg)
	}
	if err := checkStemSet(work); err != nil {
		return Song{}, err
	}
	// Keep only what the song needs; Import takes every *.wav.
	files, _ := filepath.Glob(filepath.Join(work, "*.wav"))
	for _, f := range files {
		n := strings.TrimSuffix(filepath.Base(f), ".wav")
		if !contains(requiredStems, n) && n != "click" {
			os.Remove(f)
		}
	}
	if s, ok := j.published(job.ID); ok {
		return s, nil
	}
	return j.lib.Import(work, ImportOptions{Name: job.Name, Move: true, Job: job.ID})
}

// checkStemSet accepts a folder only if all six stems are readable and the
// same length (and the click too, if there is one).
func checkStemSet(dir string) error {
	var frames int64 = -1
	names := append(append([]string{}, requiredStems...), "click")
	for _, n := range names {
		p := filepath.Join(dir, n+".wav")
		info, err := readWavInfo(p)
		if err != nil {
			if n == "click" && os.IsNotExist(err) {
				continue
			}
			return fmt.Errorf("incomplete stem set: %s.wav: %v", n, err)
		}
		if info.Frames() <= 0 {
			return fmt.Errorf("incomplete stem set: %s.wav is empty", n)
		}
		if frames >= 0 && info.Frames() != frames {
			return fmt.Errorf("incomplete stem set: %s.wav has %d frames, others %d", n, info.Frames(), frames)
		}
		frames = info.Frames()
	}
	return nil
}

// scanLinesOrCR splits on \n or \r so progress bars come through as lines.
func scanLinesOrCR(data []byte, atEOF bool) (int, []byte, error) {
	for i, b := range data {
		if b == '\n' || b == '\r' {
			return i + 1, data[:i], nil
		}
	}
	if atEOF && len(data) > 0 {
		return len(data), data, nil
	}
	return 0, nil, nil
}

// defaultSeparator looks for cloud_backend/separate_cli.py near the service
// binary or the current folder, and a virtualenv Python next to it.
func defaultSeparator() []string {
	var roots []string
	if exe, err := os.Executable(); err == nil {
		d := filepath.Dir(exe)
		roots = append(roots, filepath.Join(d, "..", ".."), filepath.Join(d, ".."), d)
	}
	if wd, err := os.Getwd(); err == nil {
		roots = append(roots, filepath.Join(wd, "..", ".."), filepath.Join(wd, ".."), wd)
	}
	for _, r := range roots {
		script := filepath.Join(r, "cloud_backend", "separate_cli.py")
		if _, err := os.Stat(script); err != nil {
			continue
		}
		script, _ = filepath.Abs(script)
		for _, py := range []string{filepath.Join(filepath.Dir(script), ".venv", "bin", "python"), "python3"} {
			if filepath.IsAbs(py) {
				if _, err := os.Stat(py); err != nil {
					continue
				}
			} else if _, err := exec.LookPath(py); err != nil {
				continue
			}
			return []string{py, script}
		}
	}
	return nil
}

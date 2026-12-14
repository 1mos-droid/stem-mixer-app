package main

import (
	"encoding/binary"
	"fmt"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"syscall"
	"testing"
	"time"
)

// The test binary doubles as a stand-in separator. With FAKE_SEP set it
// behaves like separate_cli.py: --out DIR INPUT, writes six stems and a
// click. FAKE_SEP_COUNT names a file that counts attempts; FAKE_SEP_SLOW
// makes the first N attempts hang (so a test can kill them);
// FAKE_SEP_PARTIAL leaves out piano.wav.
func TestMain(m *testing.M) {
	if os.Getenv("FAKE_SEP") != "" {
		os.Exit(fakeSeparator(os.Args[1:]))
	}
	os.Exit(m.Run())
}

func fakeSeparator(args []string) int {
	var out string
	for i := 0; i < len(args); i++ {
		if args[i] == "--out" && i+1 < len(args) {
			out = args[i+1]
		}
	}
	attempt := 1
	if f := os.Getenv("FAKE_SEP_COUNT"); f != "" {
		b, _ := os.ReadFile(f)
		attempt, _ = strconv.Atoi(strings.TrimSpace(string(b)))
		attempt++
		os.WriteFile(f, []byte(strconv.Itoa(attempt)), 0o644)
	}
	fmt.Fprintln(os.Stderr, " 10%|█         |")
	// Write some stems first, so a killed attempt leaves a partial set.
	writeFakeWav(filepath.Join(out, "vocals.wav"), 44100)
	if n, _ := strconv.Atoi(os.Getenv("FAKE_SEP_SLOW")); attempt <= n {
		fmt.Fprintf(os.Stderr, "pid %d hanging\n", os.Getpid())
		time.Sleep(60 * time.Second)
	}
	for _, n := range []string{"drums", "bass", "piano", "guitar", "other", "click"} {
		if n == "piano" && os.Getenv("FAKE_SEP_PARTIAL") != "" {
			continue
		}
		writeFakeWav(filepath.Join(out, n+".wav"), 44100)
	}
	os.WriteFile(filepath.Join(out, "separation.json"), []byte("{}"), 0o644)
	fmt.Fprintln(os.Stderr, "100%|██████████|")
	return 0
}

func writeFakeWav(path string, frames int) {
	buf := make([]byte, 44+frames*2)
	copy(buf, "RIFF")
	binary.LittleEndian.PutUint32(buf[4:], uint32(36+frames*2))
	copy(buf[8:], "WAVEfmt ")
	binary.LittleEndian.PutUint32(buf[16:], 16)
	binary.LittleEndian.PutUint16(buf[20:], 1)
	binary.LittleEndian.PutUint16(buf[22:], 1)
	binary.LittleEndian.PutUint32(buf[24:], 44100)
	binary.LittleEndian.PutUint32(buf[28:], 88200)
	binary.LittleEndian.PutUint16(buf[32:], 2)
	binary.LittleEndian.PutUint16(buf[34:], 16)
	copy(buf[36:], "data")
	binary.LittleEndian.PutUint32(buf[40:], uint32(frames*2))
	os.WriteFile(path, buf, 0o644)
}

type jobsHarness struct {
	*harness
	jobs *Jobs
	data string
	stop chan struct{}
}

func newJobsHarness(t *testing.T, maxTries int) *jobsHarness {
	h := newHarness(t)
	data := filepath.Join(h.tmp, "data")
	t.Setenv("FAKE_SEP", "1")
	t.Setenv("FAKE_SEP_COUNT", filepath.Join(h.tmp, "count"))
	j, err := NewJobs(h.svc, h.lib, data, []string{os.Args[0]}, maxTries)
	if err != nil {
		t.Fatal(err)
	}
	j.baseDelay = 50 * time.Millisecond
	h.svc.AddExtension(j)
	os.WriteFile(filepath.Join(data, "inbox", "next song.mp3"), []byte("not really audio"), 0o644)
	jh := &jobsHarness{harness: h, jobs: j, data: data, stop: make(chan struct{})}
	t.Cleanup(func() { close(jh.stop) })
	return jh
}

func (jh *jobsHarness) job(id string) Job {
	jh.jobs.mu.Lock()
	defer jh.jobs.mu.Unlock()
	return *jh.jobs.find(id)
}

func (jh *jobsHarness) songsFromJob(id string) int {
	n := 0
	for _, s := range jh.lib.List() {
		if s.Job == id {
			n++
		}
	}
	return n
}

func waitLong(t *testing.T, what string, cond func() bool) {
	t.Helper()
	deadline := time.Now().Add(20 * time.Second)
	for time.Now().Before(deadline) {
		if cond() {
			return
		}
		time.Sleep(20 * time.Millisecond)
	}
	t.Fatalf("timed out waiting for %s", what)
}

// The loaded song's files must never change while jobs run.
func snapshot(t *testing.T, dir string) map[string]string {
	out := map[string]string{}
	filepath.Walk(dir, func(p string, info os.FileInfo, err error) error {
		if err == nil && !info.IsDir() && strings.HasSuffix(p, ".wav") {
			out[p] = fmt.Sprintf("%d %d", info.Size(), info.ModTime().UnixNano())
		}
		return nil
	})
	return out
}

func TestJobPublishesCompleteSongOnce(t *testing.T) {
	jh := newJobsHarness(t, 3)
	before := snapshot(t, jh.lib.SongDir(jh.song.ID))
	go jh.jobs.Run(jh.stop)
	if err := jh.svc.Command(Command{Op: "job_add", Name: "next song.mp3"}); err != nil {
		t.Fatal(err)
	}
	var id string
	waitLong(t, "job done", func() bool {
		jh.jobs.mu.Lock()
		defer jh.jobs.mu.Unlock()
		if len(jh.jobs.list) == 1 && jh.jobs.list[0].State == "done" {
			id = jh.jobs.list[0].ID
			return true
		}
		return false
	})
	j := jh.job(id)
	song, err := jh.lib.Get(j.Song)
	if err != nil {
		t.Fatal(err)
	}
	if got := strings.Join(song.Tracks, ","); got != "vocals,drums,bass,piano,guitar,other,click" {
		t.Fatalf("tracks %s", got)
	}
	if song.Name != "next song" || jh.songsFromJob(id) != 1 {
		t.Fatalf("song %+v, %d from job", song, jh.songsFromJob(id))
	}
	if left, _ := filepath.Glob(filepath.Join(jh.data, "jobs", "work", "*")); len(left) != 0 {
		t.Fatalf("work folders left: %v", left)
	}
	if after := snapshot(t, jh.lib.SongDir(jh.song.ID)); fmt.Sprint(after) != fmt.Sprint(before) {
		t.Fatal("a job changed the files of another song")
	}
	// Adding the same file again while one is queued does nothing; once done it can be redone.
	st := jh.jobs.State().(map[string]any)
	if inbox := st["inbox"].([]map[string]any); len(inbox) != 1 || inbox[0]["queued"].(bool) {
		t.Fatalf("inbox state %v", inbox)
	}
}

func TestKilledWorkerIsRetriedAndPublishesOnce(t *testing.T) {
	jh := newJobsHarness(t, 3)
	t.Setenv("FAKE_SEP_SLOW", "1") // the first attempt hangs
	go jh.jobs.Run(jh.stop)
	job, err := jh.jobs.Add("next song.mp3")
	if err != nil {
		t.Fatal(err)
	}
	var pid int
	waitLong(t, "worker start", func() bool {
		jh.jobs.mu.Lock()
		defer jh.jobs.mu.Unlock()
		if jh.jobs.running != nil && jh.jobs.running.Process != nil {
			pid = jh.jobs.running.Process.Pid
			return true
		}
		return false
	})
	time.Sleep(300 * time.Millisecond) // let it write its first stem
	// What "pkill -f separate_cli" does in the failure demo.
	if err := syscall.Kill(pid, syscall.SIGKILL); err != nil {
		t.Fatal(err)
	}
	waitLong(t, "retry to finish", func() bool { return jh.job(job.ID).State == "done" })
	j := jh.job(job.ID)
	if j.Attempts != 2 {
		t.Fatalf("attempts %d, want 2", j.Attempts)
	}
	if n := jh.songsFromJob(job.ID); n != 1 {
		t.Fatalf("%d songs published, want 1", n)
	}
	log, _ := os.ReadFile(filepath.Join(jh.data, "jobs", "logs", job.ID+".log"))
	if !strings.Contains(string(log), "attempt 2") {
		t.Fatalf("log: %s", log)
	}
}

func TestIncompleteStemSetIsNeverPublished(t *testing.T) {
	jh := newJobsHarness(t, 2)
	t.Setenv("FAKE_SEP_PARTIAL", "1")
	go jh.jobs.Run(jh.stop)
	job, err := jh.jobs.Add("next song.mp3")
	if err != nil {
		t.Fatal(err)
	}
	waitLong(t, "failure", func() bool { return jh.job(job.ID).State == "failed" })
	j := jh.job(job.ID)
	if j.Attempts != 2 || !strings.Contains(j.Error, "piano") {
		t.Fatalf("job %+v", j)
	}
	if n := len(jh.lib.List()); n != 1 {
		t.Fatalf("%d songs, want only the original", n)
	}
	// Retry from the phone after fixing the cause.
	os.Unsetenv("FAKE_SEP_PARTIAL")
	if err := jh.svc.Command(Command{Op: "job_retry", Name: job.ID}); err != nil {
		t.Fatal(err)
	}
	waitLong(t, "done after retry", func() bool { return jh.job(job.ID).State == "done" })
}

func TestServiceRestartResumesJobs(t *testing.T) {
	jh := newJobsHarness(t, 3)
	job, err := jh.jobs.Add("next song.mp3")
	if err != nil {
		t.Fatal(err)
	}
	// Pretend the service died mid-run, with an unfinished work folder.
	jh.jobs.mu.Lock()
	jh.jobs.find(job.ID).State = "running"
	jh.jobs.find(job.ID).Attempts = 1
	jh.jobs.saveLocked()
	jh.jobs.mu.Unlock()
	os.MkdirAll(filepath.Join(jh.data, "jobs", "work", job.ID+"-try1"), 0o755)

	j2, err := NewJobs(jh.svc, jh.lib, jh.data, []string{os.Args[0]}, 3)
	if err != nil {
		t.Fatal(err)
	}
	j2.baseDelay = 50 * time.Millisecond
	if st := j2.find(job.ID).State; st != "retrying" {
		t.Fatalf("state after restart %s", st)
	}
	if left, _ := filepath.Glob(filepath.Join(jh.data, "jobs", "work", "*")); len(left) != 0 {
		t.Fatalf("work folders left: %v", left)
	}
	go j2.Run(jh.stop)
	waitLong(t, "done", func() bool {
		j2.mu.Lock()
		defer j2.mu.Unlock()
		return j2.find(job.ID).State == "done"
	})

	// If the song was published but the queue wasn't saved, the next
	// attempt finds the song instead of publishing a second one.
	j2.mu.Lock()
	j2.find(job.ID).State = "queued"
	j2.saveLocked()
	j2.mu.Unlock()
	j2.kick()
	waitLong(t, "done again", func() bool {
		j2.mu.Lock()
		defer j2.mu.Unlock()
		return j2.find(job.ID).State == "done"
	})
	if n := jh.songsFromJob(job.ID); n != 1 {
		t.Fatalf("%d songs from one job", n)
	}
}

func TestJobAddRejectsPathsOutsideInbox(t *testing.T) {
	jh := newJobsHarness(t, 3)
	for _, bad := range []string{"../songs/x.mp3", ".hidden.mp3", "", "sub/x.mp3"} {
		if _, err := jh.jobs.Add(bad); err == nil {
			t.Fatalf("%q was accepted", bad)
		}
	}
	off, _ := NewJobs(jh.svc, jh.lib, jh.data, nil, 3)
	if _, err := off.Add("next song.mp3"); err == nil {
		t.Fatal("queue without a separator accepted a job")
	}
}

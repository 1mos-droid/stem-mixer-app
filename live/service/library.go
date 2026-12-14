package main

import (
	"encoding/binary"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"math"
	"os"
	"path/filepath"
	"regexp"
	"sort"
	"strings"
	"sync"
	"time"
)

// The library lives in DATA/songs/<id>/:
//
//	song.json                 name, loops, mixer settings, last position
//	versions/normal/*.wav     the stems and click.wav
//	versions/practice75/*.wav the slowed practice version, when prepared
//
// A version folder is only ever created by renaming a finished temporary
// folder into place, so a folder that exists is complete.

const maxTracks = 8 // the engine mixes up to 8 tracks

var stemOrder = []string{"vocals", "drums", "bass", "piano", "guitar", "other"}

type Loop struct {
	Name  string  `json:"name"`
	Start float64 `json:"start"`
	End   float64 `json:"end"`
}

type TrackMix struct {
	Gain float64 `json:"gain"`
	Mute bool    `json:"mute"`
	Solo bool    `json:"solo"`
}

type Song struct {
	ID           string              `json:"id"`
	Name         string              `json:"name"`
	Created      time.Time           `json:"created"`
	Tracks       []string            `json:"tracks"`
	Loops        []Loop              `json:"loops"`
	Loop         Loop                `json:"loop"`
	LoopEnabled  bool                `json:"loop_enabled"`
	Mix          map[string]TrackMix `json:"mix"`
	Master       float64             `json:"master"`
	LastPosition float64             `json:"last_position"`
	LastVersion  string              `json:"last_version"`
	Job          string              `json:"job,omitempty"` // separation job that made it, if any
}

type Library struct {
	dir string
	mu  sync.Mutex
}

func NewLibrary(dataDir string) (*Library, error) {
	dir := filepath.Join(dataDir, "songs")
	if err := os.MkdirAll(dir, 0o755); err != nil {
		return nil, err
	}
	return &Library{dir: dir}, nil
}

func (l *Library) SongDir(id string) string       { return filepath.Join(l.dir, id) }
func (l *Library) VersionDir(id, v string) string { return filepath.Join(l.dir, id, "versions", v) }

func (l *Library) HasVersion(id, v string) bool {
	st, err := os.Stat(l.VersionDir(id, v))
	return err == nil && st.IsDir()
}

func (l *Library) Versions(id string) []string {
	ents, _ := os.ReadDir(filepath.Join(l.dir, id, "versions"))
	var out []string
	for _, e := range ents {
		if e.IsDir() && !strings.HasPrefix(e.Name(), ".") {
			out = append(out, e.Name())
		}
	}
	sort.Strings(out)
	return out
}

func (l *Library) List() []Song {
	l.mu.Lock()
	defer l.mu.Unlock()
	ents, _ := os.ReadDir(l.dir)
	var out []Song
	for _, e := range ents {
		if !e.IsDir() || strings.HasPrefix(e.Name(), ".") {
			continue
		}
		if s, err := l.loadLocked(e.Name()); err == nil {
			out = append(out, s)
		}
	}
	sort.Slice(out, func(i, j int) bool { return strings.ToLower(out[i].Name) < strings.ToLower(out[j].Name) })
	return out
}

func (l *Library) Get(id string) (Song, error) {
	l.mu.Lock()
	defer l.mu.Unlock()
	return l.loadLocked(id)
}

func (l *Library) loadLocked(id string) (Song, error) {
	var s Song
	b, err := os.ReadFile(filepath.Join(l.dir, id, "song.json"))
	if err != nil {
		return s, err
	}
	if err := json.Unmarshal(b, &s); err != nil {
		return s, err
	}
	s.ID = id
	if s.Mix == nil {
		s.Mix = map[string]TrackMix{}
	}
	return s, nil
}

func (l *Library) Save(s Song) error {
	l.mu.Lock()
	defer l.mu.Unlock()
	b, err := json.MarshalIndent(s, "", "  ")
	if err != nil {
		return err
	}
	return writeFileAtomic(filepath.Join(l.dir, s.ID, "song.json"), b)
}

// Update loads a song, applies fn and saves it.
func (l *Library) Update(id string, fn func(*Song)) (Song, error) {
	l.mu.Lock()
	defer l.mu.Unlock()
	s, err := l.loadLocked(id)
	if err != nil {
		return s, err
	}
	fn(&s)
	b, _ := json.MarshalIndent(s, "", "  ")
	return s, writeFileAtomic(filepath.Join(l.dir, id, "song.json"), b)
}

// TrackPaths lists the WAV files of a version in mixer order.
func (l *Library) TrackPaths(id, version string, tracks []string) ([]string, error) {
	dir := l.VersionDir(id, version)
	var out []string
	for _, t := range tracks {
		p := filepath.Join(dir, t+".wav")
		if _, err := os.Stat(p); err != nil {
			return nil, fmt.Errorf("version %s of %s is missing %s.wav", version, id, t)
		}
		out = append(out, p)
	}
	return out, nil
}

var slugRe = regexp.MustCompile(`[^a-z0-9]+`)

func slugify(name string) string {
	s := strings.Trim(slugRe.ReplaceAllString(strings.ToLower(name), "-"), "-")
	if s == "" {
		s = "song"
	}
	return s
}

// ImportOptions control how a folder of WAV stems becomes a song.
type ImportOptions struct {
	Name        string
	BPM         float64 // when > 0 and the folder has no click.wav, make one
	BeatsPerBar int
	Offset      float64 // seconds before the first beat
	Move        bool    // move files instead of copying (used for finished jobs)
	Job         string  // separation job id, recorded so a job never publishes twice
}

// Import copies WAV stems from srcDir into a new song. Only *.wav files
// are used. The standard six stem names come first, other names after,
// click last.
func (l *Library) Import(srcDir string, opt ImportOptions) (Song, error) {
	files, err := filepath.Glob(filepath.Join(srcDir, "*.wav"))
	if err != nil {
		return Song{}, err
	}
	byName := map[string]string{}
	for _, f := range files {
		n := strings.ToLower(strings.TrimSuffix(filepath.Base(f), filepath.Ext(f)))
		byName[n] = f
	}
	var tracks []string
	for _, n := range stemOrder {
		if _, ok := byName[n]; ok {
			tracks = append(tracks, n)
		}
	}
	var extra []string
	for n := range byName {
		if n != "click" && !contains(stemOrder, n) {
			extra = append(extra, n)
		}
	}
	sort.Strings(extra)
	tracks = append(tracks, extra...)
	if len(tracks) == 0 {
		return Song{}, fmt.Errorf("no stem WAV files in %s", srcDir)
	}
	_, hasClick := byName["click"]
	if hasClick || opt.BPM > 0 {
		tracks = append(tracks, "click")
	}
	if len(tracks) > maxTracks {
		return Song{}, fmt.Errorf("%d tracks found; the engine mixes up to %d", len(tracks), maxTracks)
	}
	for n, f := range byName {
		if _, err := readWavInfo(f); err != nil {
			return Song{}, fmt.Errorf("%s: %v", filepath.Base(byName[n]), err)
		}
	}

	name := opt.Name
	if name == "" {
		name = filepath.Base(filepath.Clean(srcDir))
	}
	l.mu.Lock()
	id := slugify(name)
	for i := 2; ; i++ {
		if _, err := os.Stat(filepath.Join(l.dir, id)); os.IsNotExist(err) {
			break
		}
		id = fmt.Sprintf("%s-%d", slugify(name), i)
	}
	tmp := filepath.Join(l.dir, ".import-"+id)
	l.mu.Unlock()
	os.RemoveAll(tmp)
	vdir := filepath.Join(tmp, "versions", "normal")
	if err := os.MkdirAll(vdir, 0o755); err != nil {
		return Song{}, err
	}
	fail := func(err error) (Song, error) {
		os.RemoveAll(tmp)
		return Song{}, err
	}
	for _, t := range tracks {
		src, ok := byName[t]
		if !ok {
			continue // generated click
		}
		dst := filepath.Join(vdir, t+".wav")
		if opt.Move {
			if err := os.Rename(src, dst); err == nil {
				continue
			}
		}
		if err := copyFile(src, dst); err != nil {
			return fail(err)
		}
	}
	if !hasClick && opt.BPM > 0 {
		info, err := readWavInfo(filepath.Join(vdir, tracks[0]+".wav"))
		if err != nil {
			return fail(err)
		}
		bpb := opt.BeatsPerBar
		if bpb <= 0 {
			bpb = 4
		}
		if err := writeClick(filepath.Join(vdir, "click.wav"), info.Rate, info.Seconds(), opt.BPM, bpb, opt.Offset); err != nil {
			return fail(err)
		}
	}
	s := Song{ID: id, Name: name, Created: time.Now().UTC(), Tracks: tracks, Mix: map[string]TrackMix{},
		Master: 0.708, LastVersion: "normal", Job: opt.Job}
	for _, t := range tracks {
		s.Mix[t] = TrackMix{Gain: 1}
	}
	b, _ := json.MarshalIndent(s, "", "  ")
	if err := os.WriteFile(filepath.Join(tmp, "song.json"), b, 0o644); err != nil {
		return fail(err)
	}
	l.mu.Lock()
	defer l.mu.Unlock()
	if err := os.Rename(tmp, filepath.Join(l.dir, id)); err != nil {
		os.RemoveAll(tmp)
		return Song{}, err
	}
	return s, nil
}

func contains(list []string, s string) bool {
	for _, x := range list {
		if x == s {
			return true
		}
	}
	return false
}

// writeFileAtomic writes to a temporary file, syncs it, then renames it
// over the target so readers never see a half-written file.
func writeFileAtomic(path string, data []byte) error {
	tmp, err := os.CreateTemp(filepath.Dir(path), "."+filepath.Base(path)+".tmp*")
	if err != nil {
		return err
	}
	if _, err := tmp.Write(data); err != nil {
		tmp.Close()
		os.Remove(tmp.Name())
		return err
	}
	if err := tmp.Sync(); err != nil {
		tmp.Close()
		os.Remove(tmp.Name())
		return err
	}
	tmp.Close()
	if err := os.Rename(tmp.Name(), path); err != nil {
		os.Remove(tmp.Name())
		return err
	}
	return nil
}

func copyFile(src, dst string) error {
	in, err := os.Open(src)
	if err != nil {
		return err
	}
	defer in.Close()
	out, err := os.Create(dst)
	if err != nil {
		return err
	}
	if _, err := io.Copy(out, in); err != nil {
		out.Close()
		return err
	}
	if err := out.Sync(); err != nil {
		out.Close()
		return err
	}
	return out.Close()
}

// WavInfo is what the service needs to know about a WAV file.
type WavInfo struct {
	Rate      int
	Channels  int
	Bits      int
	Format    int
	DataBytes int64
}

func (w WavInfo) Frames() int64 {
	fb := int64(w.Channels * w.Bits / 8)
	if fb == 0 {
		return 0
	}
	return w.DataBytes / fb
}

func (w WavInfo) Seconds() float64 {
	if w.Rate == 0 {
		return 0
	}
	return float64(w.Frames()) / float64(w.Rate)
}

func readWavInfo(path string) (WavInfo, error) {
	var info WavInfo
	f, err := os.Open(path)
	if err != nil {
		return info, err
	}
	defer f.Close()
	st, _ := f.Stat()
	var hdr [12]byte
	if _, err := io.ReadFull(f, hdr[:]); err != nil {
		return info, errors.New("not a WAV file")
	}
	if string(hdr[0:4]) != "RIFF" || string(hdr[8:12]) != "WAVE" {
		return info, errors.New("not a WAV file")
	}
	pos := int64(12)
	gotFmt := false
	for {
		var ch [8]byte
		if _, err := io.ReadFull(f, ch[:]); err != nil {
			break
		}
		size := int64(binary.LittleEndian.Uint32(ch[4:8]))
		pos += 8
		switch string(ch[0:4]) {
		case "fmt ":
			b := make([]byte, size)
			if _, err := io.ReadFull(f, b); err != nil || size < 16 {
				return info, errors.New("bad fmt chunk")
			}
			info.Format = int(binary.LittleEndian.Uint16(b[0:2]))
			info.Channels = int(binary.LittleEndian.Uint16(b[2:4]))
			info.Rate = int(binary.LittleEndian.Uint32(b[4:8]))
			info.Bits = int(binary.LittleEndian.Uint16(b[14:16]))
			if info.Format == 0xFFFE && size >= 26 {
				info.Format = int(binary.LittleEndian.Uint16(b[24:26]))
			}
			gotFmt = true
			pos += size
			if size%2 == 1 {
				f.Seek(1, io.SeekCurrent)
				pos++
			}
		case "data":
			if !gotFmt {
				return info, errors.New("data before fmt chunk")
			}
			remain := st.Size() - pos
			if size == 0 || size > remain {
				size = remain // header not finished (a take still being written)
			}
			info.DataBytes = size
			if info.Format != 1 && info.Format != 3 {
				return info, fmt.Errorf("unsupported WAV format %d (PCM or float only)", info.Format)
			}
			if info.Channels < 1 || info.Channels > 2 {
				return info, fmt.Errorf("%d channels; stems must be mono or stereo", info.Channels)
			}
			return info, nil
		default:
			skip := size + size%2
			if _, err := f.Seek(skip, io.SeekCurrent); err != nil {
				return info, err
			}
			pos += skip
		}
	}
	return info, errors.New("no data chunk")
}

// writeClick writes a 16-bit stereo click track: 25 ms bursts, 1.5 kHz on
// the first beat of each bar, 1 kHz on the others, with a 1 ms attack.
func writeClick(path string, rate int, seconds, bpm float64, beatsPerBar int, offset float64) error {
	frames := int64(math.Ceil(seconds * float64(rate)))
	pcm := make([]int16, frames*2)
	beat := 60.0 / bpm
	burst := int64(0.025 * float64(rate))
	attack := float64(rate) * 0.001
	for k := 0; ; k++ {
		t := offset + float64(k)*beat
		start := int64(math.Round(t * float64(rate)))
		if start >= frames {
			break
		}
		if start < 0 {
			continue
		}
		freq, amp := 1000.0, 0.35
		if k%beatsPerBar == 0 {
			freq, amp = 1500.0, 0.5
		}
		for i := int64(0); i < burst && start+i < frames; i++ {
			env := math.Min(1, float64(i)/attack) * (1 - float64(i)/float64(burst))
			v := int16(amp * env * math.Sin(2*math.Pi*freq*float64(i)/float64(rate)) * 32767)
			pcm[(start+i)*2] = v
			pcm[(start+i)*2+1] = v
		}
	}
	dataBytes := uint32(len(pcm) * 2)
	buf := make([]byte, 44+len(pcm)*2)
	copy(buf[0:], "RIFF")
	binary.LittleEndian.PutUint32(buf[4:], 36+dataBytes)
	copy(buf[8:], "WAVEfmt ")
	binary.LittleEndian.PutUint32(buf[16:], 16)
	binary.LittleEndian.PutUint16(buf[20:], 1)
	binary.LittleEndian.PutUint16(buf[22:], 2)
	binary.LittleEndian.PutUint32(buf[24:], uint32(rate))
	binary.LittleEndian.PutUint32(buf[28:], uint32(rate*4))
	binary.LittleEndian.PutUint16(buf[32:], 4)
	binary.LittleEndian.PutUint16(buf[34:], 16)
	copy(buf[36:], "data")
	binary.LittleEndian.PutUint32(buf[40:], dataBytes)
	for i, v := range pcm {
		binary.LittleEndian.PutUint16(buf[44+i*2:], uint16(v))
	}
	return writeFileAtomic(path, buf)
}

// VersionInfo is versions/<name>/version.json. It is written last, inside
// the temporary folder, before the folder is renamed into place.
type VersionInfo struct {
	TimeScale float64 `json:"time_scale"` // 1 = original length, 1/0.75 = played at 75%
	Speed     float64 `json:"speed,omitempty"`
	Made      string  `json:"made,omitempty"`
}

func (l *Library) TimeScale(id, version string) float64 {
	b, err := os.ReadFile(filepath.Join(l.VersionDir(id, version), "version.json"))
	if err != nil {
		return 1
	}
	var v VersionInfo
	if json.Unmarshal(b, &v) != nil || v.TimeScale <= 0 {
		return 1
	}
	return v.TimeScale
}

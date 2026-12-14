package main

import (
	"encoding/json"
	"errors"
	"fmt"
	"log"
	"math"
	"os"
	"path/filepath"
	"strconv"
	"sync"
	"time"
)

// Service holds what the phone sees: the song that is loaded, its saved
// mixer settings and loops, and the engine's latest status. It is the
// only writer of song.json files.
type Service struct {
	lib  *Library
	eng  *EngineClient
	pair *Pairing
	hub  *Hub
	data string

	mu         sync.Mutex
	current    *Song
	version    string
	pending    *pendingLoad
	engineUp   bool
	status     EngineStatus
	statusRaw  json.RawMessage
	statusAt   time.Time
	dirty      bool
	posSavedAt time.Time
	notice     *Notice
	songs      []SongSummary
	changed    uint64
	restoring  bool

	extensions []Extension // practice versions, recording and jobs plug in here
}

// Extension lets later parts add fields to the state and handle commands.
type Extension interface {
	Name() string
	State() any
	Command(cmd Command) (handled bool, err error)
}

type pendingLoad struct {
	Song    string
	Version string
	Seek    float64 // where to put the playhead once loaded (new song only)
	Play    bool
	NewSong bool
	Since   time.Time
}

type Notice struct {
	Text  string    `json:"text"`
	Level string    `json:"level"` // info, warn, error
	At    time.Time `json:"at"`
}

type SongSummary struct {
	ID       string   `json:"id"`
	Name     string   `json:"name"`
	Versions []string `json:"versions"`
}

type serviceState struct {
	Song    string `json:"song"`
	Version string `json:"version"`
}

// Command is what the phone posts to /api/cmd.
type Command struct {
	Op      string  `json:"op"`
	Track   string  `json:"track,omitempty"`
	Value   float64 `json:"value,omitempty"`
	On      bool    `json:"on,omitempty"`
	Seconds float64 `json:"seconds,omitempty"`
	Start   float64 `json:"start,omitempty"`
	End     float64 `json:"end,omitempty"`
	Enabled bool    `json:"enabled,omitempty"`
	Name    string  `json:"name,omitempty"`
	Index   int     `json:"index,omitempty"`
	Song    string  `json:"song,omitempty"`
	Version string  `json:"version,omitempty"`
}

func NewService(dataDir string, lib *Library, eng *EngineClient, pair *Pairing) *Service {
	s := &Service{lib: lib, eng: eng, pair: pair, hub: NewHub(), data: dataDir, version: "normal"}
	eng.onStatus = s.onStatus
	eng.onEvent = s.onEvent
	eng.onConn = s.onConn
	var st serviceState
	if b, err := os.ReadFile(filepath.Join(dataDir, "state.json")); err == nil && json.Unmarshal(b, &st) == nil && st.Song != "" {
		if song, err := lib.Get(st.Song); err == nil {
			s.current = &song
			s.version = st.Version
			if s.version == "" || !lib.HasVersion(song.ID, s.version) {
				s.version = "normal"
			}
		}
	}
	s.refreshSongs()
	return s
}

func (s *Service) AddExtension(e Extension) {
	s.mu.Lock()
	s.extensions = append(s.extensions, e)
	s.mu.Unlock()
}

// Run starts the background loops: saving, broadcasting and song list refresh.
func (s *Service) Run(stop <-chan struct{}) {
	tick := time.NewTicker(100 * time.Millisecond)
	defer tick.Stop()
	var sent uint64
	n := 0
	for {
		select {
		case <-stop:
			s.saveIfDirty()
			return
		case <-tick.C:
		}
		n++
		if n%50 == 0 {
			s.refreshSongs()
		}
		if n%5 == 0 {
			s.saveIfDirty()
			s.checkPendingTimeout()
		}
		s.mu.Lock()
		c := s.changed
		s.mu.Unlock()
		if c != sent || n%10 == 0 {
			sent = c
			if b, err := json.Marshal(s.State()); err == nil {
				s.hub.Broadcast(b)
			}
		}
	}
}

func (s *Service) touch() { s.changed++ }

func (s *Service) setNotice(level, format string, args ...any) {
	msg := fmt.Sprintf(format, args...)
	log.Printf("%s: %s", level, msg)
	s.mu.Lock()
	s.notice = &Notice{Text: msg, Level: level, At: time.Now()}
	s.touch()
	s.mu.Unlock()
}

func (s *Service) refreshSongs() {
	var out []SongSummary
	for _, song := range s.lib.List() {
		out = append(out, SongSummary{ID: song.ID, Name: song.Name, Versions: s.lib.Versions(song.ID)})
	}
	s.mu.Lock()
	s.songs = out
	s.touch()
	s.mu.Unlock()
}

// State is the whole picture a phone needs, sent on every update.
func (s *Service) State() map[string]any {
	s.mu.Lock()
	st := map[string]any{
		"engine_connected": s.engineUp,
		"songs":            s.songs,
		"loading":          s.pending != nil,
		"version":          s.version,
		"notice":           s.notice,
	}
	if s.engineUp && s.statusRaw != nil && time.Since(s.statusAt) < 2*time.Second {
		st["engine"] = s.statusRaw
	} else {
		st["engine"] = nil
	}
	if s.current != nil {
		song := s.current.clone()
		st["song"] = map[string]any{
			"id": song.ID, "name": song.Name, "tracks": song.Tracks, "loops": song.Loops,
			"loop": song.Loop, "loop_enabled": song.LoopEnabled, "mix": song.Mix, "master": song.Master,
			"versions": s.lib.Versions(song.ID),
		}
	} else {
		st["song"] = nil
	}
	exts := append([]Extension(nil), s.extensions...)
	s.mu.Unlock()
	for _, e := range exts {
		st[e.Name()] = e.State()
	}
	return st
}

func (s *Service) Current() (Song, string, bool) {
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.current == nil {
		return Song{}, "", false
	}
	return s.current.clone(), s.version, true
}

func (s *Service) Status() (EngineStatus, bool) {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.status, s.engineUp && time.Since(s.statusAt) < 2*time.Second
}

func (s *Service) onConn(up bool) {
	s.mu.Lock()
	s.engineUp = up
	if !up {
		s.statusRaw = nil
		s.statusAt = time.Time{}
		if s.pending != nil {
			s.pending = nil // the engine went away mid-load; restore will load again
		}
	}
	s.touch()
	s.mu.Unlock()
	if !up {
		s.setNotice("warn", "The audio engine stopped responding. Reconnecting…")
	}
}

func (s *Service) onStatus(raw json.RawMessage, st EngineStatus) {
	s.mu.Lock()
	s.status = st
	s.statusRaw = raw
	s.statusAt = time.Now()
	s.touch()
	var restore *pendingLoad
	if s.pending == nil && !st.Loading && !s.restoring {
		switch {
		case st.Song == "" && s.current != nil:
			// The engine is empty (just started or restarted): load the
			// song this service last had, paused at its last position.
			restore = &pendingLoad{Song: s.current.ID, Version: s.version, Seek: s.current.LastPosition, NewSong: true}
		case st.Song != "" && (s.current == nil || s.current.ID != st.Song):
			// The engine kept playing while the service restarted: adopt it.
			if song, err := s.lib.Get(st.Song); err == nil {
				s.current = &song
				s.version = st.Version
			}
		case s.current != nil && st.Song == s.current.ID && st.Version != "" && st.Version != s.version:
			s.version = st.Version
		}
	}
	if s.current != nil && st.Song == s.current.ID && s.pending == nil {
		if math.Abs(s.current.LastPosition-st.Position) > 0.5 && (time.Since(s.posSavedAt) > 2*time.Second || !st.Playing) {
			s.current.LastPosition = st.Position
			s.posSavedAt = time.Now()
			s.dirty = true
		}
	}
	if restore != nil {
		s.restoring = true
	}
	s.mu.Unlock()
	if restore != nil {
		go func() {
			defer func() { s.mu.Lock(); s.restoring = false; s.mu.Unlock() }()
			log.Printf("engine has no song loaded; restoring %s (%s) at %.1f s", restore.Song, restore.Version, restore.Seek)
			if err := s.loadSong(restore.Song, restore.Version, restore.Seek, false); err != nil {
				s.setNotice("error", "Could not reload %s: %v", restore.Song, err)
			}
		}()
	}
}

func (s *Service) onEvent(ev map[string]any) {
	name, _ := ev["event"].(string)
	switch name {
	case "loaded":
		song, _ := ev["song"].(string)
		version, _ := ev["version"].(string)
		kept, _ := ev["kept_position"].(bool)
		go s.afterLoaded(song, version, kept)
	case "load_failed":
		msg, _ := ev["message"].(string)
		s.mu.Lock()
		s.pending = nil
		s.mu.Unlock()
		s.setNotice("error", "Loading failed: %s", msg)
	}
	s.mu.Lock()
	exts := append([]Extension(nil), s.extensions...)
	s.mu.Unlock()
	for _, e := range exts {
		if h, ok := e.(interface{ EngineEvent(map[string]any) }); ok {
			h.EngineEvent(ev)
		}
	}
}

// loadSong asks the engine to load a version of a song. Mixer settings,
// loop and position are applied when the engine reports it has loaded.
func (s *Service) loadSong(id, version string, seek float64, play bool) error {
	song, err := s.lib.Get(id)
	if err != nil {
		return fmt.Errorf("no song %q", id)
	}
	if version == "" {
		version = "normal"
	}
	if !s.lib.HasVersion(id, version) {
		return fmt.Errorf("%s has no %s version yet", song.Name, version)
	}
	paths, err := s.lib.TrackPaths(id, version, song.Tracks)
	if err != nil {
		return err
	}
	scale := s.lib.TimeScale(id, version)
	s.mu.Lock()
	if s.pending != nil {
		s.mu.Unlock()
		return errors.New("another song is still loading")
	}
	newSong := s.current == nil || s.current.ID != id || s.status.Song != id
	if s.current != nil && s.current.ID != id {
		s.dirty = true
		s.saveLocked()
	}
	if newSong {
		s.current = &song
	}
	s.pending = &pendingLoad{Song: id, Version: version, Seek: seek, Play: play, NewSong: newSong, Since: time.Now()}
	s.touch()
	s.mu.Unlock()

	fields := []string{"load", id, version, strconv.FormatFloat(scale, 'f', -1, 64)}
	for i, t := range song.Tracks {
		fields = append(fields, t, paths[i])
	}
	if err := s.eng.Send(fields...); err != nil {
		s.mu.Lock()
		s.pending = nil
		s.touch()
		s.mu.Unlock()
		return err
	}
	return nil
}

func (s *Service) afterLoaded(songID, version string, keptPosition bool) {
	s.mu.Lock()
	p := s.pending
	if p == nil || p.Song != songID || p.Version != version {
		s.mu.Unlock()
		return
	}
	song := s.current.clone()
	s.version = version
	s.mu.Unlock()

	var errs []error
	for _, t := range song.Tracks {
		m, ok := song.Mix[t]
		if !ok {
			m = TrackMix{Gain: 1}
		}
		errs = append(errs, s.eng.Send("gain", t, ftoa(m.Gain)), s.eng.Send("mute", t, btoa(m.Mute)), s.eng.Send("solo", t, btoa(m.Solo)))
	}
	if song.Master > 0 {
		errs = append(errs, s.eng.Send("master", ftoa(song.Master)))
	}
	if p.NewSong || !keptPosition {
		if song.Loop.End > song.Loop.Start {
			errs = append(errs, s.eng.Send("loop", ftoa(song.Loop.Start), ftoa(song.Loop.End), btoa(song.LoopEnabled)))
		}
		if p.Seek > 0 {
			errs = append(errs, s.eng.Send("seek", ftoa(p.Seek)))
		}
	}
	if p.Play {
		errs = append(errs, s.eng.Send("play"))
	}
	s.mu.Lock()
	s.pending = nil
	s.writeServiceStateLocked()
	s.touch()
	s.mu.Unlock()
	if err := errors.Join(errs...); err != nil {
		s.setNotice("warn", "Loaded %s, but some settings did not apply: %v", song.Name, err)
	}
}

func (s *Service) checkPendingTimeout() {
	s.mu.Lock()
	p := s.pending
	if p != nil && time.Since(p.Since) > 2*time.Minute {
		s.pending = nil
		s.touch()
		s.mu.Unlock()
		s.setNotice("error", "Loading %s took too long and was abandoned", p.Song)
		return
	}
	s.mu.Unlock()
}

func (s *Service) writeServiceStateLocked() {
	st := serviceState{Version: s.version}
	if s.current != nil {
		st.Song = s.current.ID
	}
	b, _ := json.Marshal(st)
	if err := writeFileAtomic(filepath.Join(s.data, "state.json"), b); err != nil {
		log.Printf("saving state: %v", err)
	}
}

func (s *Service) saveIfDirty() {
	s.mu.Lock()
	defer s.mu.Unlock()
	s.saveLocked()
}

func (s *Service) saveLocked() {
	if !s.dirty || s.current == nil {
		return
	}
	if err := s.lib.Save(*s.current); err != nil {
		log.Printf("saving %s: %v", s.current.ID, err)
		return
	}
	s.dirty = false
}

// mutate changes the current song in memory; it is saved shortly after.
func (s *Service) mutate(fn func(song *Song)) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.current == nil {
		return errors.New("no song is loaded")
	}
	fn(s.current)
	s.dirty = true
	s.touch()
	return nil
}

func (s *Service) Command(c Command) error {
	s.mu.Lock()
	exts := append([]Extension(nil), s.extensions...)
	loading := s.pending != nil
	s.mu.Unlock()
	for _, e := range exts {
		if handled, err := e.Command(c); handled {
			return err
		}
	}
	trackCmd := c.Op == "gain" || c.Op == "mute" || c.Op == "solo" || c.Op == "master" || c.Op == "loop" || c.Op == "loop_use"
	if loading && trackCmd {
		return errors.New("a song is still loading; try again in a moment")
	}
	switch c.Op {
	case "play", "pause", "toggle":
		return s.eng.Send(c.Op)
	case "seek":
		return s.eng.Send("seek", ftoa(math.Max(0, c.Seconds)))
	case "gain":
		v := clamp(c.Value, 0, 2)
		if err := s.eng.Send("gain", c.Track, ftoa(v)); err != nil {
			return err
		}
		return s.mutate(func(song *Song) { m := song.Mix[c.Track]; m.Gain = v; song.Mix[c.Track] = m })
	case "mute":
		if err := s.eng.Send("mute", c.Track, btoa(c.On)); err != nil {
			return err
		}
		return s.mutate(func(song *Song) { m := song.Mix[c.Track]; m.Mute = c.On; song.Mix[c.Track] = m })
	case "solo":
		if err := s.eng.Send("solo", c.Track, btoa(c.On)); err != nil {
			return err
		}
		return s.mutate(func(song *Song) { m := song.Mix[c.Track]; m.Solo = c.On; song.Mix[c.Track] = m })
	case "master":
		v := clamp(c.Value, 0, 1.4)
		if err := s.eng.Send("master", ftoa(v)); err != nil {
			return err
		}
		return s.mutate(func(song *Song) { song.Master = v })
	case "loop":
		if c.End <= c.Start || c.Start < 0 {
			return errors.New("the loop end has to be after its start")
		}
		if c.End-c.Start < 0.1 {
			return errors.New("a loop has to be at least 0.1 seconds long")
		}
		if err := s.eng.Send("loop", ftoa(c.Start), ftoa(c.End), btoa(c.Enabled)); err != nil {
			return err
		}
		return s.mutate(func(song *Song) { song.Loop = Loop{Start: c.Start, End: c.End}; song.LoopEnabled = c.Enabled })
	case "loop_save":
		return s.mutate(func(song *Song) {
			name := c.Name
			if name == "" {
				name = fmt.Sprintf("Loop %d", len(song.Loops)+1)
			}
			l := song.Loop
			if c.End > c.Start {
				l = Loop{Start: c.Start, End: c.End}
			}
			l.Name = name
			song.Loops = append(song.Loops, l)
		})
	case "loop_use":
		cur, _, ok := s.Current()
		if !ok || c.Index < 0 || c.Index >= len(cur.Loops) {
			return errors.New("no such loop")
		}
		l := cur.Loops[c.Index]
		if err := s.eng.Send("loop", ftoa(l.Start), ftoa(l.End), "1"); err != nil {
			return err
		}
		if err := s.eng.Send("seek", ftoa(l.Start)); err != nil {
			return err
		}
		return s.mutate(func(song *Song) { song.Loop = l; song.LoopEnabled = true })
	case "loop_delete":
		return s.mutate(func(song *Song) {
			if c.Index >= 0 && c.Index < len(song.Loops) {
				song.Loops = append(song.Loops[:c.Index], song.Loops[c.Index+1:]...)
			}
		})
	case "song":
		song, err := s.lib.Get(c.Song)
		if err != nil {
			return fmt.Errorf("no song %q", c.Song)
		}
		return s.loadSong(song.ID, "normal", song.LastPosition, false)
	case "version":
		cur, _, ok := s.Current()
		if !ok {
			return errors.New("no song is loaded")
		}
		st, _ := s.Status()
		return s.loadSong(cur.ID, c.Version, 0, st.Playing)
	case "reset_mix":
		cur, _, ok := s.Current()
		if !ok {
			return errors.New("no song is loaded")
		}
		for _, t := range cur.Tracks {
			_ = s.eng.Send("gain", t, "1")
			_ = s.eng.Send("mute", t, "0")
			_ = s.eng.Send("solo", t, "0")
		}
		_ = s.eng.Send("master", "0.708")
		return s.mutate(func(song *Song) {
			for _, t := range song.Tracks {
				song.Mix[t] = TrackMix{Gain: 1}
			}
			song.Master = 0.708
		})
	}
	return fmt.Errorf("unknown command %q", c.Op)
}

func ftoa(v float64) string { return strconv.FormatFloat(v, 'f', 6, 64) }
func btoa(b bool) string {
	if b {
		return "1"
	}
	return "0"
}
func clamp(v, lo, hi float64) float64 { return math.Max(lo, math.Min(hi, v)) }

// clone copies a song so it can be read without holding the lock.
func (s *Song) clone() Song {
	c := *s
	c.Mix = make(map[string]TrackMix, len(s.Mix))
	for k, v := range s.Mix {
		c.Mix[k] = v
	}
	c.Loops = append([]Loop(nil), s.Loops...)
	c.Tracks = append([]string(nil), s.Tracks...)
	return c
}

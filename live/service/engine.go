package main

import (
	"bufio"
	"encoding/json"
	"errors"
	"fmt"
	"log"
	"net"
	"strings"
	"sync"
	"time"
)

// EngineClient keeps a connection to the C++ engine's control socket.
// It reconnects on its own, passes status lines and events to the
// handlers, and matches each command with the ack or error the engine
// sends back (the engine answers commands in order).
type EngineClient struct {
	socket   string
	onStatus func(raw json.RawMessage, st EngineStatus)
	onEvent  func(ev map[string]any)
	onConn   func(connected bool)

	mu      sync.Mutex
	conn    net.Conn
	pending []chan reply
	closed  bool
}

type reply struct {
	ok  bool
	msg string
}

// EngineStatus is the part of the engine's status line the service reads.
type EngineStatus struct {
	Song      string  `json:"song"`
	Version   string  `json:"version"`
	TimeScale float64 `json:"time_scale"`
	Playing   bool    `json:"playing"`
	Position  float64 `json:"position"`
	Duration  float64 `json:"duration"`
	Loading   bool    `json:"loading"`
	Loop      struct {
		Enabled bool    `json:"enabled"`
		Start   float64 `json:"start"`
		End     float64 `json:"end"`
	} `json:"loop"`
	Recording struct {
		Active bool   `json:"active"`
		Path   string `json:"path"`
	} `json:"recording"`
	Tracks []struct {
		Name string `json:"name"`
	} `json:"tracks"`
	Monitor float64 `json:"monitor"`
	Device  struct {
		Name            string `json:"name"`
		HostAPI         string `json:"host_api"`
		Rate            int    `json:"rate"`
		FramesPerBuffer int    `json:"frames_per_buffer"`
		InputChannels   int    `json:"input_channels"`
	} `json:"device"`
}

var errNotConnected = errors.New("audio engine is not connected")

func NewEngineClient(socket string) *EngineClient {
	return &EngineClient{socket: socket}
}

// Run connects and reconnects until Close is called.
func (c *EngineClient) Run() {
	backoff := 200 * time.Millisecond
	for {
		c.mu.Lock()
		closed := c.closed
		c.mu.Unlock()
		if closed {
			return
		}
		conn, err := net.Dial("unix", c.socket)
		if err != nil {
			time.Sleep(backoff)
			if backoff < 2*time.Second {
				backoff *= 2
			}
			continue
		}
		backoff = 200 * time.Millisecond
		c.mu.Lock()
		c.conn = conn
		c.mu.Unlock()
		log.Printf("engine: connected to %s", c.socket)
		if c.onConn != nil {
			c.onConn(true)
		}
		c.readLoop(conn)
		c.mu.Lock()
		c.conn = nil
		for _, p := range c.pending {
			p <- reply{false, errNotConnected.Error()}
		}
		c.pending = nil
		c.mu.Unlock()
		conn.Close()
		log.Printf("engine: disconnected")
		if c.onConn != nil {
			c.onConn(false)
		}
	}
}

func (c *EngineClient) readLoop(conn net.Conn) {
	sc := bufio.NewScanner(conn)
	sc.Buffer(make([]byte, 64*1024), 4*1024*1024)
	for sc.Scan() {
		line := sc.Bytes()
		var head struct {
			Type    string `json:"type"`
			Message string `json:"message"`
		}
		if json.Unmarshal(line, &head) != nil {
			continue
		}
		switch head.Type {
		case "status":
			if c.onStatus != nil {
				var st EngineStatus
				_ = json.Unmarshal(line, &st)
				raw := make(json.RawMessage, len(line))
				copy(raw, line)
				c.onStatus(raw, st)
			}
		case "event":
			if c.onEvent != nil {
				var ev map[string]any
				if json.Unmarshal(line, &ev) == nil {
					c.onEvent(ev)
				}
			}
		case "ack", "error":
			c.mu.Lock()
			if len(c.pending) > 0 {
				p := c.pending[0]
				c.pending = c.pending[1:]
				p <- reply{head.Type == "ack", head.Message}
			}
			c.mu.Unlock()
		}
	}
}

// Send sends one command (fields are joined with tabs) and waits for
// the engine's answer.
func (c *EngineClient) Send(fields ...string) error {
	for _, f := range fields {
		if strings.ContainsAny(f, "\t\n") {
			return fmt.Errorf("field %q contains a tab or newline", f)
		}
	}
	ch := make(chan reply, 1)
	c.mu.Lock()
	if c.conn == nil {
		c.mu.Unlock()
		return errNotConnected
	}
	c.pending = append(c.pending, ch)
	_ = c.conn.SetWriteDeadline(time.Now().Add(2 * time.Second))
	_, err := c.conn.Write([]byte(strings.Join(fields, "\t") + "\n"))
	if err != nil {
		c.pending = c.pending[:len(c.pending)-1]
		c.conn.Close()
		c.mu.Unlock()
		return err
	}
	c.mu.Unlock()
	select {
	case r := <-ch:
		if !r.ok {
			return fmt.Errorf("engine: %s", r.msg)
		}
		return nil
	case <-time.After(3 * time.Second):
		return errors.New("engine did not answer in time")
	}
}

func (c *EngineClient) Connected() bool {
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.conn != nil
}

func (c *EngineClient) Close() {
	c.mu.Lock()
	c.closed = true
	if c.conn != nil {
		c.conn.Close()
	}
	c.mu.Unlock()
}

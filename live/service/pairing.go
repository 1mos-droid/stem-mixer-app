package main

import (
	"crypto/rand"
	"crypto/sha256"
	"crypto/subtle"
	"encoding/hex"
	"encoding/json"
	"fmt"
	"math/big"
	"os"
	"path/filepath"
	"sync"
	"time"
)

// Pairing hands out long-lived tokens to phones that type the 6-digit
// code shown on the laptop. Only hashes of tokens are stored.
type Pairing struct {
	path string

	mu       sync.Mutex
	code     string
	expires  time.Time
	failures int
	tokens   map[string]PairedDevice // sha256(token) -> device
}

type PairedDevice struct {
	Name    string    `json:"name"`
	Paired  time.Time `json:"paired"`
	LastUse time.Time `json:"last_use"`
}

const (
	codeLifetime   = 10 * time.Minute
	maxCodeFailure = 5
)

func NewPairing(dataDir string) (*Pairing, error) {
	p := &Pairing{path: filepath.Join(dataDir, "paired-devices.json"), tokens: map[string]PairedDevice{}}
	if b, err := os.ReadFile(p.path); err == nil {
		if err := json.Unmarshal(b, &p.tokens); err != nil {
			return nil, fmt.Errorf("%s: %v", p.path, err)
		}
	}
	p.newCodeLocked()
	return p, nil
}

func (p *Pairing) newCodeLocked() {
	n, _ := rand.Int(rand.Reader, big.NewInt(1000000))
	p.code = fmt.Sprintf("%06d", n.Int64())
	p.expires = time.Now().Add(codeLifetime)
	p.failures = 0
}

// Code returns the current pairing code, making a new one if it expired.
func (p *Pairing) Code() (string, time.Time) {
	p.mu.Lock()
	defer p.mu.Unlock()
	if time.Now().After(p.expires) {
		p.newCodeLocked()
	}
	return p.code, p.expires
}

// Pair checks a code and returns a new token. A code works once, and
// after five wrong tries it is replaced.
func (p *Pairing) Pair(code, deviceName string) (string, error) {
	p.mu.Lock()
	defer p.mu.Unlock()
	if time.Now().After(p.expires) {
		p.newCodeLocked()
		return "", fmt.Errorf("that code has expired; use the new code on the laptop")
	}
	if subtle.ConstantTimeCompare([]byte(code), []byte(p.code)) != 1 {
		p.failures++
		if p.failures >= maxCodeFailure {
			p.newCodeLocked()
			return "", fmt.Errorf("too many wrong codes; the laptop shows a new one")
		}
		return "", fmt.Errorf("wrong code")
	}
	b := make([]byte, 32)
	if _, err := rand.Read(b); err != nil {
		return "", err
	}
	token := hex.EncodeToString(b)
	if deviceName == "" {
		deviceName = "phone"
	}
	now := time.Now().UTC()
	p.tokens[hashToken(token)] = PairedDevice{Name: deviceName, Paired: now, LastUse: now}
	p.newCodeLocked()
	if err := p.saveLocked(); err != nil {
		return "", err
	}
	return token, nil
}

func (p *Pairing) Valid(token string) bool {
	if token == "" {
		return false
	}
	p.mu.Lock()
	defer p.mu.Unlock()
	_, ok := p.tokens[hashToken(token)]
	return ok
}

// Forget removes every paired device.
func (p *Pairing) Forget() error {
	p.mu.Lock()
	defer p.mu.Unlock()
	p.tokens = map[string]PairedDevice{}
	return p.saveLocked()
}

func (p *Pairing) Devices() []PairedDevice {
	p.mu.Lock()
	defer p.mu.Unlock()
	var out []PairedDevice
	for _, d := range p.tokens {
		out = append(out, d)
	}
	return out
}

func (p *Pairing) saveLocked() error {
	b, _ := json.MarshalIndent(p.tokens, "", "  ")
	if err := os.MkdirAll(filepath.Dir(p.path), 0o700); err != nil {
		return err
	}
	if err := writeFileAtomic(p.path, b); err != nil {
		return err
	}
	return os.Chmod(p.path, 0o600)
}

func hashToken(t string) string {
	h := sha256.Sum256([]byte(t))
	return hex.EncodeToString(h[:])
}

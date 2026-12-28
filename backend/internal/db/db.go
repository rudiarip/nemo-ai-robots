package db

import (
        "encoding/json"
        "fmt"
        "os"
        "path/filepath"
        "strings"
        "sync"
        "time"
)

// File-backed store on the data volume (lightweight; no CGO / no heavy sqlite deps).
// Path typically /data/nemo.json in Docker.

type Store struct {
        path string
        mu   sync.Mutex
        data persist
}

type persist struct {
        Devices  []Device            `json:"devices"`
        Sessions map[string]int64    `json:"sessions"` // token -> expires unix
        Settings map[string]string   `json:"settings"`
}

// DeviceCapabilities describes optional hardware features per robot.
// When omitted on legacy v1.0 devices, defaults apply (imu=true, motors=false, speaker_hz=16000).
type DeviceCapabilities struct {
        IMU       bool   `json:"imu"`
        Motors    bool   `json:"motors"`
        Display   string `json:"display,omitempty"`
        SpeakerHz int    `json:"speaker_hz,omitempty"`
}

type Device struct {
        ID           string              `json:"id"`
        Name         string              `json:"name"`
        Token        string              `json:"token"`
        DeviceType   string              `json:"device_type,omitempty"` // "v1" (default) or "v2"
        Capabilities *DeviceCapabilities `json:"capabilities,omitempty"`
        Online       bool                `json:"online"`
        LastSeen     *time.Time          `json:"last_seen,omitempty"`
        CreatedAt    time.Time           `json:"created_at"`
        Memory       []string            `json:"memory,omitempty"` // short facts Nemo remembers (max 8)
}

// EffectiveDeviceType returns "v2" or defaults to "v1" for legacy records.
func (d Device) EffectiveDeviceType() string {
        if strings.EqualFold(strings.TrimSpace(d.DeviceType), "v2") {
                return "v2"
        }
        return "v1"
}

// EffectiveCapabilities fills safe defaults when Capabilities is nil.
func (d Device) EffectiveCapabilities() DeviceCapabilities {
        if d.Capabilities != nil {
                c := *d.Capabilities
                if c.SpeakerHz <= 0 {
                        c.SpeakerHz = 16000
                }
                if c.Display == "" {
                        if d.EffectiveDeviceType() == "v2" {
                                c.Display = "tft_st7789"
                        } else {
                                c.Display = "oled_ssd1306"
                        }
                }
                return c
        }
        if d.EffectiveDeviceType() == "v2" {
                return DeviceCapabilities{
                        IMU:       false,
                        Motors:    true,
                        Display:   "tft_st7789",
                        SpeakerHz: 16000,
                }
        }
        return DeviceCapabilities{
                IMU:       true,
                Motors:    false,
                Display:   "oled_ssd1306",
                SpeakerHz: 16000,
        }
}

const maxDeviceMemory = 8

func Open(path string) (*Store, error) {
        // accept *.db from env examples but store json alongside
        if filepath.Ext(path) == ".db" {
                path = path[:len(path)-3] + ".json"
        }
        if err := os.MkdirAll(filepath.Dir(path), 0o755); err != nil {
                return nil, err
        }
        s := &Store{
                path: path,
                data: persist{
                        Devices:  []Device{},
                        Sessions: map[string]int64{},
                        Settings: map[string]string{},
                },
        }
        if _, err := os.Stat(path); err == nil {
                b, err := os.ReadFile(path)
                if err != nil {
                        return nil, err
                }
                if len(b) > 0 {
                        if err := json.Unmarshal(b, &s.data); err != nil {
                                return nil, err
                        }
                }
        }
        if s.data.Sessions == nil {
                s.data.Sessions = map[string]int64{}
        }
        if s.data.Settings == nil {
                s.data.Settings = map[string]string{}
        }
        if s.data.Devices == nil {
                s.data.Devices = []Device{}
        }
        return s, s.flush()
}

func (s *Store) Close() error {
        s.mu.Lock()
        defer s.mu.Unlock()
        return s.flushLocked()
}

func (s *Store) flush() error {
        s.mu.Lock()
        defer s.mu.Unlock()
        return s.flushLocked()
}

func (s *Store) flushLocked() error {
        b, err := json.MarshalIndent(s.data, "", "  ")
        if err != nil {
                return err
        }
        tmp := s.path + ".tmp"
        if err := os.WriteFile(tmp, b, 0o644); err != nil {
                return err
        }
        return os.Rename(tmp, s.path)
}

func (s *Store) CreateDeviceWithID(id, name, token string) (Device, error) {
        return s.CreateDeviceWithOptions(id, name, token, "v1", nil)
}

func (s *Store) CreateDeviceWithOptions(id, name, token, deviceType string, caps *DeviceCapabilities) (Device, error) {
        s.mu.Lock()
        defer s.mu.Unlock()
        dt := strings.ToLower(strings.TrimSpace(deviceType))
        if dt != "v2" {
                dt = "v1"
        }
        d := Device{ID: id, Name: name, Token: token, DeviceType: dt, Capabilities: caps, CreatedAt: time.Now().UTC()}
        s.data.Devices = append(s.data.Devices, d)
        return d, s.flushLocked()
}

func (s *Store) ListDevices(online map[string]bool) ([]Device, error) {
        s.mu.Lock()
        defer s.mu.Unlock()
        out := make([]Device, len(s.data.Devices))
        copy(out, s.data.Devices)
        for i := range out {
                if online != nil {
                        out[i].Online = online[out[i].ID]
                }
        }
        return out, nil
}

func (s *Store) DeleteDevice(id string) error {
        s.mu.Lock()
        defer s.mu.Unlock()
        filtered := s.data.Devices[:0]
        found := false
        for _, d := range s.data.Devices {
                if d.ID == id {
                        found = true
                        continue
                }
                filtered = append(filtered, d)
        }
        if !found {
                return fmt.Errorf("not found")
        }
        s.data.Devices = filtered
        return s.flushLocked()
}

func (s *Store) FindDeviceByToken(token string) (Device, error) {
        s.mu.Lock()
        defer s.mu.Unlock()
        for _, d := range s.data.Devices {
                if d.Token == token {
                        return d, nil
                }
        }
        return Device{}, fmt.Errorf("not found")
}

func (s *Store) TouchDevice(id string) error {
        s.mu.Lock()
        defer s.mu.Unlock()
        now := time.Now().UTC()
        for i := range s.data.Devices {
                if s.data.Devices[i].ID == id {
                        s.data.Devices[i].LastSeen = &now
                        return s.flushLocked()
                }
        }
        return fmt.Errorf("not found")
}

func (s *Store) CreateSession(token string, ttl time.Duration) error {
        s.mu.Lock()
        defer s.mu.Unlock()
        s.data.Sessions[token] = time.Now().UTC().Add(ttl).Unix()
        return s.flushLocked()
}

func (s *Store) ValidSession(token string) bool {
        s.mu.Lock()
        defer s.mu.Unlock()
        exp, ok := s.data.Sessions[token]
        if !ok {
                return false
        }
        if time.Now().UTC().Unix() >= exp {
                delete(s.data.Sessions, token)
                _ = s.flushLocked()
                return false
        }
        return true
}

func (s *Store) DeleteSession(token string) error {
        s.mu.Lock()
        defer s.mu.Unlock()
        delete(s.data.Sessions, token)
        return s.flushLocked()
}

func (s *Store) SetSetting(key, value string) error {
        s.mu.Lock()
        defer s.mu.Unlock()
        s.data.Settings[key] = value
        return s.flushLocked()
}

func (s *Store) GetSetting(key, def string) string {
        s.mu.Lock()
        defer s.mu.Unlock()
        if v, ok := s.data.Settings[key]; ok {
                return v
        }
        return def
}

func (s *Store) GetMemory(id string) []string {
        s.mu.Lock()
        defer s.mu.Unlock()
        for _, d := range s.data.Devices {
                if d.ID == id {
                        out := make([]string, len(d.Memory))
                        copy(out, d.Memory)
                        return out
                }
        }
        return nil
}

func (s *Store) AppendMemory(id, fact string) ([]string, error) {
        s.mu.Lock()
        defer s.mu.Unlock()
        fact = strings.TrimSpace(fact)
        if fact == "" {
                return nil, fmt.Errorf("empty fact")
        }
        if len(fact) > 120 {
                fact = fact[:120]
        }
        for i := range s.data.Devices {
                if s.data.Devices[i].ID != id {
                        continue
                }
                mem := append([]string{}, s.data.Devices[i].Memory...)
                lower := strings.ToLower(fact)
                for _, m := range mem {
                        if strings.ToLower(m) == lower {
                                return mem, s.flushLocked()
                        }
                }
                mem = append(mem, fact)
                if len(mem) > maxDeviceMemory {
                        mem = mem[len(mem)-maxDeviceMemory:]
                }
                s.data.Devices[i].Memory = mem
                return mem, s.flushLocked()
        }
        return nil, fmt.Errorf("not found")
}

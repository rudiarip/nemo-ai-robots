package tests

import (
	"bytes"
	"encoding/binary"
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"net/url"
	"path/filepath"
	"testing"
	"time"

	"github.com/gorilla/websocket"
	"github.com/rudiarip/nemo-ai-robots/backend/internal/api"
	"github.com/rudiarip/nemo-ai-robots/backend/internal/config"
	"github.com/rudiarip/nemo-ai-robots/backend/internal/db"
	"github.com/rudiarip/nemo-ai-robots/backend/internal/gemini"
	"github.com/rudiarip/nemo-ai-robots/backend/internal/ws"
)

func openTestStore(t *testing.T) *db.Store {
	t.Helper()
	store, err := db.Open(filepath.Join(t.TempDir(), "nemo.json"))
	if err != nil {
		t.Fatalf("open test store: %v", err)
	}
	t.Cleanup(func() { _ = store.Close() })
	return store
}

func TestDeviceTypeAndCapabilitiesDefaults(t *testing.T) {
	store := openTestStore(t)

	v1, err := store.CreateDeviceWithID("dev-v1", "Nemo v1", "tok-v1")
	if err != nil {
		t.Fatalf("create v1: %v", err)
	}
	if got := v1.EffectiveDeviceType(); got != "v1" {
		t.Fatalf("v1 EffectiveDeviceType = %q, want v1", got)
	}
	c1 := v1.EffectiveCapabilities()
	if !c1.IMU || c1.Motors || c1.SpeakerHz != 16000 || c1.Display != "oled_ssd1306" {
		t.Fatalf("unexpected v1 default caps: %+v", c1)
	}

	v2, err := store.CreateDeviceWithOptions("dev-v2", "Nemo v2", "tok-v2", "v2", nil)
	if err != nil {
		t.Fatalf("create v2: %v", err)
	}
	if got := v2.EffectiveDeviceType(); got != "v2" {
		t.Fatalf("v2 EffectiveDeviceType = %q, want v2", got)
	}
	c2 := v2.EffectiveCapabilities()
	if c2.IMU || !c2.Motors || c2.SpeakerHz != 16000 || c2.Display != "tft_st7789" {
		t.Fatalf("unexpected v2 default caps: %+v", c2)
	}
}

func TestAPICreateDeviceV2(t *testing.T) {
	store := openTestStore(t)
	hub := ws.NewHub(store)
	cfg := config.Config{
		AdminPassword:     "secret",
		SessionCookieName: "nemo_session",
		CORSOrigin:        "*",
	}
	srv := api.New(cfg, store, hub, &gemini.LiveClient{})

	if err := store.CreateSession("sess-1", time.Hour); err != nil {
		t.Fatalf("create session: %v", err)
	}

	body := `{"name":"Nemo Meja v2","device_type":"v2","capabilities":{"imu":false,"motors":true,"display":"tft_st7789","speaker_hz":16000}}`
	req := httptest.NewRequest(http.MethodPost, "/api/devices", bytes.NewBufferString(body))
	req.Header.Set("Content-Type", "application/json")
	req.AddCookie(&http.Cookie{Name: cfg.SessionCookieName, Value: "sess-1"})

	rr := httptest.NewRecorder()
	srv.Handler().ServeHTTP(rr, req)
	if rr.Code != http.StatusCreated {
		t.Fatalf("POST /api/devices status = %d, body = %s", rr.Code, rr.Body.String())
	}
	var created db.Device
	if err := json.Unmarshal(rr.Body.Bytes(), &created); err != nil {
		t.Fatalf("unmarshal response: %v", err)
	}
	if created.DeviceType != "v2" || created.Capabilities == nil || !created.Capabilities.Motors {
		t.Fatalf("unexpected created device: %+v", created)
	}
}

func TestDownsample24kTo16k(t *testing.T) {
	if ws.PlayFrameBytes != 1280 {
		t.Fatalf("PlayFrameBytes = %d, want 1280 (40ms @ 16kHz)", ws.PlayFrameBytes)
	}

	inSamples := []int16{100, 200, 400, -100, -300, -500}
	in := make([]byte, len(inSamples)*2)
	for i, s := range inSamples {
		binary.LittleEndian.PutUint16(in[2*i:], uint16(s))
	}

	out := ws.Downsample24kTo16k(in)
	if len(out) != 8 {
		t.Fatalf("output len = %d bytes, want 8 (4 samples)", len(out))
	}
	got := make([]int16, 4)
	for i := range got {
		got[i] = int16(binary.LittleEndian.Uint16(out[2*i:]))
	}
	want := []int16{100, 300, -100, -400}
	for i := range want {
		if got[i] != want[i] {
			t.Fatalf("sample[%d] = %d, want %d (full=%v)", i, got[i], want[i], got)
		}
	}

	short := []byte{1, 2, 3, 4}
	if res := ws.Downsample24kTo16k(short); !bytes.Equal(res, short) {
		t.Fatalf("short buffer modified: got %v want %v", res, short)
	}
}

func TestEmotionMotionMapAndActions(t *testing.T) {
	emotions := []string{
		"happy", "laugh", "love", "wink", "cool", "surprised", "scared",
		"suspicious", "angry", "sad", "shy", "dizzy", "cold", "bored",
	}
	for _, e := range emotions {
		act, ok := ws.EmotionMotionAction(e)
		if !ok || act == "" {
			t.Fatalf("missing motion mapping for emotion %q", e)
		}
		if !ws.IsValidMotorAction(act) {
			t.Fatalf("emotion %q maps to invalid motor action %q", e, act)
		}
	}
	if ws.IsValidMotorAction("fly_away") {
		t.Fatalf("unexpected valid action: fly_away")
	}
}

func TestWebSocketAuthOKIncludesCapabilities(t *testing.T) {
	store := openTestStore(t)
	if _, err := store.CreateDeviceWithOptions("dev-ws-v2", "Nemo WS v2", "tok-ws-v2", "v2", nil); err != nil {
		t.Fatalf("create device: %v", err)
	}
	hub := ws.NewHub(store)
	srv := httptest.NewServer(http.HandlerFunc(hub.HandleDevice))
	defer srv.Close()

	u, err := url.Parse(srv.URL)
	if err != nil {
		t.Fatalf("parse server url: %v", err)
	}
	u.Scheme = "ws"
	u.Path = "/ws/device"

	conn, _, err := websocket.DefaultDialer.Dial(u.String(), nil)
	if err != nil {
		t.Fatalf("ws dial: %v", err)
	}
	defer conn.Close()

	if err := conn.WriteJSON(map[string]string{"type": "auth", "token": "tok-ws-v2"}); err != nil {
		t.Fatalf("write auth: %v", err)
	}
	var reply struct {
		Type         string                `json:"type"`
		DeviceID     string                `json:"device_id"`
		DeviceType   string                `json:"device_type"`
		Capabilities db.DeviceCapabilities `json:"capabilities"`
	}
	if err := conn.ReadJSON(&reply); err != nil {
		t.Fatalf("read auth_ok: %v", err)
	}
	if reply.Type != "auth_ok" || reply.DeviceID != "dev-ws-v2" || reply.DeviceType != "v2" {
		t.Fatalf("unexpected auth_ok: %+v", reply)
	}
	if !reply.Capabilities.Motors || reply.Capabilities.IMU || reply.Capabilities.SpeakerHz != 16000 {
		t.Fatalf("unexpected auth_ok capabilities: %+v", reply.Capabilities)
	}
}
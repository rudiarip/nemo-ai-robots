package ws

import (
	"context"
	"encoding/base64"
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"path/filepath"
	"strings"
	"testing"
	"time"

	"github.com/gorilla/websocket"
	"github.com/rudiarip/nemo-ai-robots/backend/internal/db"
	"github.com/rudiarip/nemo-ai-robots/backend/internal/gemini"
)

// loudPCM returns PCM16 LE samples loud enough to pass vadStartPeak.
func loudPCM(n int) []byte {
	if n < 2 {
		n = 2
	}
	n &^= 1
	b := make([]byte, n)
	for i := 0; i < n; i += 2 {
		b[i], b[i+1] = 0x00, 0x40 // 16384
	}
	return b
}

// Fake Gemini: after the first mic audio, replies with 0.2 s of audio and a set_emotion call.
func newFakeGemini(t *testing.T, micFrames chan int) *httptest.Server {
	up := websocket.Upgrader{CheckOrigin: func(*http.Request) bool { return true }}
	return httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		c, err := up.Upgrade(w, r, nil)
		if err != nil {
			return
		}
		defer c.Close()
		var setup map[string]any
		if c.ReadJSON(&setup) != nil {
			return
		}
		_ = c.WriteJSON(map[string]any{"setupComplete": map[string]any{}})
		replied := false
		for {
			var m map[string]any
			if c.ReadJSON(&m) != nil {
				return
			}
			if _, ok := m["realtimeInput"]; !ok {
				continue
			}
			micFrames <- 1
			if replied {
				continue
			}
			replied = true
			pcm := make([]byte, 9600) // 0.2 s @ 24 kHz
			_ = c.WriteJSON(map[string]any{"serverContent": map[string]any{
				"modelTurn": map[string]any{"parts": []map[string]any{{
					"inlineData": map[string]any{"mimeType": "audio/pcm;rate=24000",
						"data": base64.StdEncoding.EncodeToString(pcm)},
				}}},
			}})
			_ = c.WriteJSON(map[string]any{"toolCall": map[string]any{"functionCalls": []map[string]any{{
				"id": "1", "name": "set_emotion", "args": map[string]any{"emotion": "love"},
			}}}})
			_ = c.WriteJSON(map[string]any{"serverContent": map[string]any{"turnComplete": true}})
		}
	}))
}

func TestHubVoiceSession(t *testing.T) {
	store, err := db.Open(filepath.Join(t.TempDir(), "nemo.json"))
	if err != nil {
		t.Fatal(err)
	}
	defer store.Close()
	if _, err := store.CreateDeviceWithID("dev1", "desk", "tok123"); err != nil {
		t.Fatal(err)
	}

	micFrames := make(chan int, 64)
	gsrv := newFakeGemini(t, micFrames)
	defer gsrv.Close()
	g := gemini.New("k", "m")
	g.LiveURL = "ws" + strings.TrimPrefix(gsrv.URL, "http")

	hub := NewHub(store)
	hub.EnableVoice(g, nil)
	hsrv := httptest.NewServer(http.HandlerFunc(hub.HandleDevice))
	defer hsrv.Close()

	dev, _, err := websocket.DefaultDialer.Dial("ws"+strings.TrimPrefix(hsrv.URL, "http"), nil)
	if err != nil {
		t.Fatal(err)
	}
	defer dev.Close()

	readJSON := func() map[string]any {
		t.Helper()
		_ = dev.SetReadDeadline(time.Now().Add(5 * time.Second))
		mt, data, err := dev.ReadMessage()
		if err != nil {
			t.Fatalf("read: %v", err)
		}
		if mt != websocket.TextMessage {
			t.Fatalf("expected text frame, got binary (%d bytes)", len(data))
		}
		var m map[string]any
		_ = json.Unmarshal(data, &m)
		return m
	}

	_ = dev.WriteJSON(map[string]string{"type": "auth", "token": "tok123"})
	if m := readJSON(); m["type"] != "auth_ok" {
		t.Fatalf("auth: %v", m)
	}
	_ = dev.WriteJSON(map[string]string{"type": "session_start"})
	if m := readJSON(); m["type"] != "session_start_ack" {
		t.Fatalf("session_start: %v", m)
	}

	// Mic audio goes up -> Gemini replies (must exceed vadStartPeak; idle frames are dropped).
	_ = dev.WriteMessage(websocket.BinaryMessage, loudPCM(640))
	select {
	case <-micFrames:
	case <-time.After(3 * time.Second):
		t.Fatal("mic audio never reached Gemini")
	}

	var gotEmotion bool
	var audioBytes, frames int
	deadline := time.Now().Add(4 * time.Second)
	for audioBytes < 9600 || !gotEmotion {
		if time.Now().After(deadline) {
			t.Fatalf("timeout: audio=%d emotion=%v", audioBytes, gotEmotion)
		}
		_ = dev.SetReadDeadline(time.Now().Add(2 * time.Second))
		mt, data, err := dev.ReadMessage()
		if err != nil {
			t.Fatalf("read: %v", err)
		}
		if mt == websocket.BinaryMessage {
			if len(data) > playFrameBytes {
				t.Fatalf("frame %d bytes > %d", len(data), playFrameBytes)
			}
			audioBytes += len(data)
			frames++
			continue
		}
		var m map[string]any
		_ = json.Unmarshal(data, &m)
		if m["type"] == "set_emotion" && m["emotion"] == "love" {
			gotEmotion = true
		}
	}
	if frames < 5 { // 9600 B / 1920 B
		t.Fatalf("expected >=5 paced frames, got %d", frames)
	}

	// Half-duplex: while Nemo speaks (echo tail), mic audio must be dropped.
	for len(micFrames) > 0 {
		<-micFrames
	}
	_ = dev.WriteMessage(websocket.BinaryMessage, loudPCM(640))
	select {
	case <-micFrames:
		t.Fatal("mic audio should be muted right after playback")
	case <-time.After(200 * time.Millisecond):
	}

	_ = dev.WriteJSON(map[string]string{"type": "session_end"})
	for {
		_ = dev.SetReadDeadline(time.Now().Add(2 * time.Second))
		mt, data, err := dev.ReadMessage()
		if err != nil {
			t.Fatalf("waiting session_end_ack: %v", err)
		}
		if mt == websocket.BinaryMessage {
			continue
		}
		var m map[string]any
		_ = json.Unmarshal(data, &m)
		if m["type"] == "session_end_ack" {
			break
		}
	}
}

func TestHubVoiceWithoutKey(t *testing.T) {
	store, err := db.Open(filepath.Join(t.TempDir(), "nemo.json"))
	if err != nil {
		t.Fatal(err)
	}
	defer store.Close()
	_, _ = store.CreateDeviceWithID("dev1", "desk", "tok123")

	hub := NewHub(store)
	hub.EnableVoice(gemini.New("", ""), nil)
	hsrv := httptest.NewServer(http.HandlerFunc(hub.HandleDevice))
	defer hsrv.Close()

	dev, _, err := websocket.DefaultDialer.Dial("ws"+strings.TrimPrefix(hsrv.URL, "http"), nil)
	if err != nil {
		t.Fatal(err)
	}
	defer dev.Close()
	_ = dev.WriteJSON(map[string]string{"type": "auth", "token": "tok123"})
	_ = dev.WriteJSON(map[string]string{"type": "session_start"})

	var sawErr, sawEnd bool
	for i := 0; i < 4 && !(sawErr && sawEnd); i++ {
		_ = dev.SetReadDeadline(time.Now().Add(2 * time.Second))
		var m map[string]any
		if err := dev.ReadJSON(&m); err != nil {
			t.Fatal(err)
		}
		switch m["type"] {
		case "error":
			sawErr = true
		case "session_end_ack":
			sawEnd = true
		}
	}
	if !sawErr || !sawEnd {
		t.Fatalf("expected error + session_end_ack, err=%v end=%v", sawErr, sawEnd)
	}
}

func TestHubWatchdogUnblocksStuckThinking(t *testing.T) {
	store, err := db.Open(filepath.Join(t.TempDir(), "nemo.json"))
	if err != nil {
		t.Fatal(err)
	}
	defer store.Close()
	if _, err := store.CreateDeviceWithID("dev1", "desk", "tok123"); err != nil {
		t.Fatal(err)
	}

	// Fake Gemini that never replies after setupComplete.
	up := websocket.Upgrader{CheckOrigin: func(*http.Request) bool { return true }}
	gsrv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		c, err := up.Upgrade(w, r, nil)
		if err != nil {
			return
		}
		defer c.Close()
		var m map[string]any
		if c.ReadJSON(&m) != nil {
			return
		}
		_ = c.WriteJSON(map[string]any{"setupComplete": map[string]any{}})
		for {
			if _, _, err := c.ReadMessage(); err != nil {
				return
			}
		}
	}))
	defer gsrv.Close()

	g := gemini.New("k", "m")
	g.LiveURL = "ws" + strings.TrimPrefix(gsrv.URL, "http")
	hub := NewHub(store)
	hub.EnableVoice(g, nil)
	hsrv := httptest.NewServer(http.HandlerFunc(hub.HandleDevice))
	defer hsrv.Close()

	dev, _, err := websocket.DefaultDialer.Dial("ws"+strings.TrimPrefix(hsrv.URL, "http"), nil)
	if err != nil {
		t.Fatal(err)
	}
	defer dev.Close()

	_ = dev.WriteJSON(map[string]string{"type": "auth", "token": "tok123"})
	_ = dev.WriteJSON(map[string]string{"type": "session_start"})

	// Wait for session_start_ack + initial listening.
	for i := 0; i < 3; i++ {
		_ = dev.SetReadDeadline(time.Now().Add(2 * time.Second))
		var m map[string]any
		if err := dev.ReadJSON(&m); err != nil {
			t.Fatal(err)
		}
	}

	// Simulate an expired awaitReplyUntil while ESP32 has mic_tx=false.
	hub.mu.RLock()
	d := hub.online["dev1"]
	hub.mu.RUnlock()
	vs := d.session()
	if vs == nil {
		t.Fatal("expected active voice session")
	}
	vs.replyPending.Store(true)
	vs.thinkAnnounced.Store(true)
	vs.awaitReplyUntil.Store(time.Now().Add(-time.Second).UnixNano())

	if !hub.checkAwaitTimeout(context.Background(), d, vs, time.Now()) {
		t.Fatal("watchdog should have triggered")
	}

	var sawMicOn, sawListening bool
	for i := 0; i < 2; i++ {
		_ = dev.SetReadDeadline(time.Now().Add(2 * time.Second))
		var m map[string]any
		if err := dev.ReadJSON(&m); err != nil {
			t.Fatal(err)
		}
		if m["type"] == "mic_tx" && m["enable"] == true {
			sawMicOn = true
		}
		if m["type"] == "voice_state" && m["state"] == "listening" {
			sawListening = true
		}
	}
	if !sawMicOn || !sawListening {
		t.Fatalf("watchdog did not reopen mic & listening: micOn=%v listening=%v", sawMicOn, sawListening)
	}
}

func TestHubAutoReconnectOn1011AndBlocksSleepy(t *testing.T) {
	store, err := db.Open(filepath.Join(t.TempDir(), "nemo.json"))
	if err != nil {
		t.Fatal(err)
	}
	defer store.Close()
	if _, err := store.CreateDeviceWithID("dev1", "desk", "tok123"); err != nil {
		t.Fatal(err)
	}

	up := websocket.Upgrader{CheckOrigin: func(*http.Request) bool { return true }}
	conns := make(chan int, 4)
	attempt := 0
	gsrv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		c, err := up.Upgrade(w, r, nil)
		if err != nil {
			return
		}
		defer c.Close()
		var setup map[string]any
		if c.ReadJSON(&setup) != nil {
			return
		}
		attempt++
		n := attempt
		conns <- n
		_ = c.WriteJSON(map[string]any{"setupComplete": map[string]any{}})
		if n == 1 {
			// Simulate Gemini sending sleepy emotion, then crashing with 1011.
			_ = c.WriteJSON(map[string]any{
				"toolCall": map[string]any{
					"functionCalls": []map[string]any{{
						"id": "e1", "name": "set_emotion", "args": map[string]any{"emotion": "sleepy"},
					}},
				},
			})
			time.Sleep(40 * time.Millisecond)
			_ = c.WriteMessage(websocket.CloseMessage,
				websocket.FormatCloseMessage(websocket.CloseInternalServerErr, "Internal error occurred."))
			return
		}
		for {
			if _, _, err := c.ReadMessage(); err != nil {
				return
			}
		}
	}))
	defer gsrv.Close()

	g := gemini.New("k", "m")
	g.LiveURL = "ws" + strings.TrimPrefix(gsrv.URL, "http")
	hub := NewHub(store)
	hub.EnableVoice(g, nil)
	hsrv := httptest.NewServer(http.HandlerFunc(hub.HandleDevice))
	defer hsrv.Close()

	dev, _, err := websocket.DefaultDialer.Dial("ws"+strings.TrimPrefix(hsrv.URL, "http"), nil)
	if err != nil {
		t.Fatal(err)
	}
	defer dev.Close()

	_ = dev.WriteJSON(map[string]string{"type": "auth", "token": "tok123"})
	_ = dev.WriteJSON(map[string]string{"type": "session_start"})

	// Wait for 2nd Gemini connection (auto-reconnect after 1011).
	for i := 0; i < 2; i++ {
		select {
		case <-conns:
		case <-time.After(3 * time.Second):
			t.Fatalf("expected 2 Gemini connections (initial + auto-reconnect), got %d", i)
		}
	}

	// Drain messages from device socket: must NOT receive session_end_ack or sleepy emotion.
	var sawHappy, sawMicTrue bool
	deadline := time.Now().Add(2 * time.Second)
	for time.Now().Before(deadline) && !(sawHappy && sawMicTrue) {
		_ = dev.SetReadDeadline(time.Now().Add(1 * time.Second))
		var m map[string]any
		if err := dev.ReadJSON(&m); err != nil {
			t.Fatal(err)
		}
		if m["type"] == "session_end_ack" {
			t.Fatal("transient 1011 should auto-reconnect without sending session_end_ack")
		}
		if m["type"] == "set_emotion" {
			if m["emotion"] == "sleepy" {
				t.Fatal("set_emotion(sleepy) must be mapped to awake emotion during voice chat")
			}
			if m["emotion"] == "happy" {
				sawHappy = true
			}
		}
		if m["type"] == "mic_tx" && m["enable"] == true {
			sawMicTrue = true
		}
	}
	if !sawHappy || !sawMicTrue {
		t.Fatalf("expected happy emotion + mic_tx=true after reconnect, happy=%v mic=%v", sawHappy, sawMicTrue)
	}
}

func TestEmotionAutoResetPerTurn(t *testing.T) {
	v := &voiceSession{}
	v.recordEmotion("sad")
	// Turn 1 (where sad was set): should NOT reset yet.
	if v.shouldResetEmotionOnTurnEnd() {
		t.Fatal("should keep sad at end of the turn where it was set")
	}
	// Turn 2 (no new set_emotion called): should auto-reset to happy.
	if !v.shouldResetEmotionOnTurnEnd() {
		t.Fatal("should auto-reset sad to happy on next turn without set_emotion")
	}
	// Turn 3 (already happy): should not redundantly reset.
	if v.shouldResetEmotionOnTurnEnd() {
		t.Fatal("already happy should not trigger reset")
	}
}

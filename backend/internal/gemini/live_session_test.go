package gemini

import (
	"context"
	"encoding/base64"
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"
	"time"

	"github.com/gorilla/websocket"
)

// fakeGemini speaks just enough of the Live protocol: setup -> setupComplete,
// first audio chunk -> model audio + set_emotion tool call + turnComplete.
func fakeGemini(t *testing.T, toolResp chan map[string]any, setupSeen chan map[string]any) *httptest.Server {
	t.Helper()
	up := websocket.Upgrader{CheckOrigin: func(*http.Request) bool { return true }}
	return httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		conn, err := up.Upgrade(w, r, nil)
		if err != nil {
			return
		}
		defer conn.Close()

		var setup map[string]any
		if err := conn.ReadJSON(&setup); err != nil {
			return
		}
		setupSeen <- setup
		// Real Gemini sends JSON inside binary frames.
		_ = conn.WriteMessage(websocket.BinaryMessage, []byte(`{"setupComplete":{}}`))

		sentReply := false
		for {
			_, data, err := conn.ReadMessage()
			if err != nil {
				return
			}
			var m map[string]any
			if json.Unmarshal(data, &m) != nil {
				continue
			}
			if tr, ok := m["toolResponse"]; ok {
				toolResp <- tr.(map[string]any)
				continue
			}
			if _, ok := m["realtimeInput"]; ok && !sentReply {
				sentReply = true
				pcm := make([]byte, 3840) // 80 ms @ 24 kHz
				_ = conn.WriteJSON(map[string]any{
					"serverContent": map[string]any{
						"modelTurn": map[string]any{
							"parts": []map[string]any{{
								"inlineData": map[string]any{
									"mimeType": "audio/pcm;rate=24000",
									"data":     base64.StdEncoding.EncodeToString(pcm),
								},
							}},
						},
					},
				})
				_ = conn.WriteJSON(map[string]any{
					"toolCall": map[string]any{
						"functionCalls": []map[string]any{{
							"id": "call-1", "name": "set_emotion",
							"args": map[string]any{"emotion": "love"},
						}},
					},
				})
				_ = conn.WriteJSON(map[string]any{
					"serverContent": map[string]any{"turnComplete": true},
				})
			}
		}
	}))
}

func TestLiveSessionRoundTrip(t *testing.T) {
	toolResp := make(chan map[string]any, 1)
	setupSeen := make(chan map[string]any, 1)
	srv := fakeGemini(t, toolResp, setupSeen)
	defer srv.Close()

	c := New("test-key", "gemini-test-model")
	c.LiveURL = "ws" + strings.TrimPrefix(srv.URL, "http")

	audio := make(chan []byte, 4)
	tools := make(chan string, 4)
	turn := make(chan struct{}, 1)
	closed := make(chan error, 1)

	ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancel()

	s, err := c.StartSession(ctx, "dev1", SessionHandlers{
		OnAudio:        func(p []byte) { audio <- p },
		OnTurnComplete: func() { turn <- struct{}{} },
		OnToolCall: func(name string, args map[string]any) map[string]any {
			tools <- name + ":" + args["emotion"].(string)
			return map[string]any{"ok": true}
		},
		OnClose: func(err error) { closed <- err },
	})
	if err != nil {
		t.Fatalf("StartSession: %v", err)
	}

	// setup must carry model, audio modality and our tools
	setup := (<-setupSeen)["setup"].(map[string]any)
	if got := setup["model"]; got != "models/gemini-test-model" {
		t.Fatalf("model = %v", got)
	}
	gen := setup["generationConfig"].(map[string]any)
	if mods := gen["responseModalities"].([]any); len(mods) != 1 || mods[0] != "AUDIO" {
		t.Fatalf("responseModalities = %v", mods)
	}
	if setup["tools"] == nil || setup["systemInstruction"] == nil {
		t.Fatalf("setup missing tools/systemInstruction: %v", setup)
	}

	if err := s.SendAudio(make([]byte, 640)); err != nil {
		t.Fatalf("SendAudio: %v", err)
	}

	select {
	case p := <-audio:
		if len(p) != 3840 {
			t.Fatalf("audio len = %d", len(p))
		}
	case <-ctx.Done():
		t.Fatal("no model audio")
	}
	select {
	case got := <-tools:
		if got != "set_emotion:love" {
			t.Fatalf("tool = %s", got)
		}
	case <-ctx.Done():
		t.Fatal("no tool call")
	}
	select {
	case <-turn:
	case <-ctx.Done():
		t.Fatal("no turnComplete")
	}
	select {
	case tr := <-toolResp:
		frs := tr["functionResponses"].([]any)
		fr := frs[0].(map[string]any)
		if fr["id"] != "call-1" || fr["name"] != "set_emotion" {
			t.Fatalf("toolResponse = %v", fr)
		}
	case <-ctx.Done():
		t.Fatal("server never got toolResponse")
	}

	s.Close()
	select {
	case err := <-closed:
		if err != nil {
			t.Fatalf("OnClose err = %v (local close should be clean)", err)
		}
	case <-ctx.Done():
		t.Fatal("OnClose not called")
	}
	if err := s.SendAudio([]byte{1, 2}); err == nil {
		t.Fatal("SendAudio after Close should fail")
	}
}

func TestStartSessionWithoutKey(t *testing.T) {
	c := New("", "")
	if _, err := c.StartSession(context.Background(), "d", SessionHandlers{}); err == nil {
		t.Fatal("expected error without API key")
	}
}

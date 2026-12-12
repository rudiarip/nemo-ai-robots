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
	}, nil, "Waktu lokal pengguna sekarang (Asia/Jakarta): Sabtu 21:00, periode malam.")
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
	if tc, ok := gen["thinkingConfig"].(map[string]any); !ok || tc["thinkingBudget"] != float64(0) {
		t.Fatalf("expected thinkingBudget=0, got %v", gen["thinkingConfig"])
	}
	if setup["contextWindowCompression"] == nil || setup["sessionResumption"] == nil {
		t.Fatalf("expected compression & resumption in setup: %v", setup)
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
		if fr["scheduling"] != "SILENT" {
			t.Fatalf("expected SILENT scheduling for non-blocking set_emotion, got %v", fr["scheduling"])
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

func TestPickLiveModel(t *testing.T) {
	got := pickLiveModel([]string{
		"models/gemini-2.0-flash-live-001",
		"models/gemini-2.5-flash-native-audio-preview-09-2025",
		"models/gemini-2.5-flash-native-audio-latest",
	})
	if got != "models/gemini-2.5-flash-native-audio-latest" {
		t.Fatalf("picked %s", got)
	}
	if pickLiveModel(nil) != "" {
		t.Fatal("empty list should pick nothing")
	}
}

// Real Gemini closes with 1008 "... is not found ..." for a bad model name.
// StartSession must discover a valid Live model and retry.
func TestStartSessionFallsBackToDiscoveredModel(t *testing.T) {
	up := websocket.Upgrader{CheckOrigin: func(*http.Request) bool { return true }}
	attempts := make(chan string, 4)
	ws := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		conn, err := up.Upgrade(w, r, nil)
		if err != nil {
			return
		}
		defer conn.Close()
		var m map[string]any
		if conn.ReadJSON(&m) != nil {
			return
		}
		model := m["setup"].(map[string]any)["model"].(string)
		attempts <- model
		if model != "models/good-native-audio" {
			_ = conn.WriteMessage(websocket.CloseMessage, websocket.FormatCloseMessage(
				websocket.ClosePolicyViolation,
				model+" is not found for API version v1beta, or is not supported for bidiGenerateContent."))
			return
		}
		_ = conn.WriteJSON(map[string]any{"setupComplete": map[string]any{}})
		for {
			if _, _, err := conn.ReadMessage(); err != nil {
				return
			}
		}
	}))
	defer ws.Close()

	rest := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		_, _ = w.Write([]byte(`{"models":[
			{"name":"models/gemini-2.5-flash","supportedGenerationMethods":["generateContent"]},
			{"name":"models/good-native-audio","supportedGenerationMethods":["bidiGenerateContent"]}]}`))
	}))
	defer rest.Close()

	c := New("k", "old-invalid-model")
	c.LiveURL = "ws" + strings.TrimPrefix(ws.URL, "http")
	c.ModelsURL = rest.URL

	ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancel()
	s, err := c.StartSession(ctx, "d", SessionHandlers{}, nil, "")
	if err != nil {
		t.Fatalf("StartSession: %v", err)
	}
	defer s.Close()

	if first := <-attempts; first != "models/old-invalid-model" {
		t.Fatalf("first attempt = %s", first)
	}
	if second := <-attempts; second != "models/good-native-audio" {
		t.Fatalf("second attempt = %s", second)
	}
	if c.liveModel() != "models/good-native-audio" {
		t.Fatalf("fallback not remembered: %s", c.liveModel())
	}
}

func TestStartSessionWithoutKey(t *testing.T) {
	c := New("", "")
	if _, err := c.StartSession(context.Background(), "d", SessionHandlers{}, nil, ""); err == nil {
		t.Fatal("expected error without API key")
	}
}

func TestAsyncToolCallDoesNotBlockAudioAndRespectsCancellation(t *testing.T) {
	up := websocket.Upgrader{CheckOrigin: func(*http.Request) bool { return true }}
	toolResp := make(chan map[string]any, 4)
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		conn, err := up.Upgrade(w, r, nil)
		if err != nil {
			return
		}
		defer conn.Close()
		var setup map[string]any
		if conn.ReadJSON(&setup) != nil {
			return
		}
		_ = conn.WriteJSON(map[string]any{"setupComplete": map[string]any{}})
		// Send a slow tool call, immediately followed by audio and a cancellation for the tool.
		_ = conn.WriteJSON(map[string]any{
			"toolCall": map[string]any{
				"functionCalls": []map[string]any{{
					"id": "slow-1", "name": "get_weather", "args": map[string]any{},
				}},
			},
		})
		_ = conn.WriteJSON(map[string]any{
			"serverContent": map[string]any{
				"modelTurn": map[string]any{
					"parts": []map[string]any{{
						"inlineData": map[string]any{
							"mimeType": "audio/pcm;rate=24000",
							"data":     base64.StdEncoding.EncodeToString(make([]byte, 1920)),
						},
					}},
				},
			},
		})
		_ = conn.WriteJSON(map[string]any{
			"toolCallCancellation": map[string]any{"ids": []string{"slow-1"}},
		})
		for {
			var m map[string]any
			if conn.ReadJSON(&m) != nil {
				return
			}
			if tr, ok := m["toolResponse"].(map[string]any); ok {
				toolResp <- tr
			}
		}
	}))
	defer srv.Close()

	c := New("k", "m")
	c.LiveURL = "ws" + strings.TrimPrefix(srv.URL, "http")

	audio := make(chan []byte, 2)
	toolUnblock := make(chan struct{})
	toolStarted := make(chan struct{}, 1)

	ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancel()

	s, err := c.StartSession(ctx, "d", SessionHandlers{
		OnAudio: func(pcm []byte) { audio <- pcm },
		OnToolCall: func(name string, args map[string]any) map[string]any {
			toolStarted <- struct{}{}
			<-toolUnblock
			return map[string]any{"ok": true}
		},
	}, nil, "")
	if err != nil {
		t.Fatalf("StartSession: %v", err)
	}
	defer s.Close()

	// Audio must arrive even while OnToolCall is still blocked!
	select {
	case p := <-audio:
		if len(p) != 1920 {
			t.Fatalf("audio len=%d", len(p))
		}
	case <-time.After(2 * time.Second):
		t.Fatal("audio blocked by slow tool call")
	}

	<-toolStarted
	// Give readLoop a moment to process toolCallCancellation, then unblock tool.
	time.Sleep(50 * time.Millisecond)
	close(toolUnblock)

	select {
	case tr := <-toolResp:
		t.Fatalf("cancelled tool call should not send toolResponse, got %v", tr)
	case <-time.After(150 * time.Millisecond):
	}
}

func TestSessionResumptionAndGoAway(t *testing.T) {
	up := websocket.Upgrader{CheckOrigin: func(*http.Request) bool { return true }}
	setupHandles := make(chan string, 2)
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		conn, err := up.Upgrade(w, r, nil)
		if err != nil {
			return
		}
		defer conn.Close()
		var setup map[string]any
		if conn.ReadJSON(&setup) != nil {
			return
		}
		sr, _ := setup["setup"].(map[string]any)["sessionResumption"].(map[string]any)
		h, _ := sr["handle"].(string)
		setupHandles <- h
		_ = conn.WriteJSON(map[string]any{"setupComplete": map[string]any{}})
		_ = conn.WriteJSON(map[string]any{
			"sessionResumptionUpdate": map[string]any{
				"newHandle": "handle-abc",
				"resumable": true,
			},
		})
		_ = conn.WriteJSON(map[string]any{
			"goAway": map[string]any{"timeLeft": "30s"},
		})
		for {
			if _, _, err := conn.ReadMessage(); err != nil {
				return
			}
		}
	}))
	defer srv.Close()

	c := New("k", "m")
	c.LiveURL = "ws" + strings.TrimPrefix(srv.URL, "http")

	gotHandle := make(chan string, 1)
	gotGoAway := make(chan string, 1)
	ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancel()

	s, err := c.StartSessionWithHandle(ctx, "d", SessionHandlers{
		OnResumptionHandle: func(h string) { gotHandle <- h },
		OnGoAway:           func(tl string) { gotGoAway <- tl },
	}, nil, "", "prev-handle")
	if err != nil {
		t.Fatalf("StartSessionWithHandle: %v", err)
	}
	defer s.Close()

	if h := <-setupHandles; h != "prev-handle" {
		t.Fatalf("setup handle = %q, want prev-handle", h)
	}
	if h := <-gotHandle; h != "handle-abc" {
		t.Fatalf("OnResumptionHandle = %q", h)
	}
	if tl := <-gotGoAway; tl != "30s" {
		t.Fatalf("OnGoAway = %q", tl)
	}
	if s.ResumptionHandle() != "handle-abc" {
		t.Fatalf("ResumptionHandle() = %q", s.ResumptionHandle())
	}
}

func TestSetupDegradesWhenThinkingConfigRejected(t *testing.T) {
	up := websocket.Upgrader{CheckOrigin: func(*http.Request) bool { return true }}
	attempts := 0
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		conn, err := up.Upgrade(w, r, nil)
		if err != nil {
			return
		}
		defer conn.Close()
		var setup map[string]any
		if conn.ReadJSON(&setup) != nil {
			return
		}
		attempts++
		gen := setup["setup"].(map[string]any)["generationConfig"].(map[string]any)
		if gen["thinkingConfig"] != nil {
			_ = conn.WriteMessage(websocket.CloseMessage,
				websocket.FormatCloseMessage(websocket.CloseInvalidFramePayloadData, "thinkingConfig unsupported"))
			return
		}
		_ = conn.WriteJSON(map[string]any{"setupComplete": map[string]any{}})
		for {
			if _, _, err := conn.ReadMessage(); err != nil {
				return
			}
		}
	}))
	defer srv.Close()

	c := New("k", "m")
	c.LiveURL = "ws" + strings.TrimPrefix(srv.URL, "http")
	ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancel()
	s, err := c.StartSession(ctx, "d", SessionHandlers{}, nil, "")
	if err != nil {
		t.Fatalf("StartSession failed to degrade: %v", err)
	}
	defer s.Close()
	if attempts != 2 {
		t.Fatalf("attempts = %d, want 2", attempts)
	}
}

func TestStartSessionSafeOmitsAdvancedSetupFields(t *testing.T) {
	up := websocket.Upgrader{CheckOrigin: func(*http.Request) bool { return true }}
	setupCh := make(chan map[string]any, 1)
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		conn, err := up.Upgrade(w, r, nil)
		if err != nil {
			return
		}
		defer conn.Close()
		var setup map[string]any
		if conn.ReadJSON(&setup) != nil {
			return
		}
		setupCh <- setup
		_ = conn.WriteJSON(map[string]any{"setupComplete": map[string]any{}})
		for {
			if _, _, err := conn.ReadMessage(); err != nil {
				return
			}
		}
	}))
	defer srv.Close()

	c := New("k", "m")
	c.LiveURL = "ws" + strings.TrimPrefix(srv.URL, "http")
	ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancel()
	s, err := c.StartSessionSafe(ctx, "d", SessionHandlers{}, nil, "")
	if err != nil {
		t.Fatalf("StartSessionSafe: %v", err)
	}
	defer s.Close()

	setup := (<-setupCh)["setup"].(map[string]any)
	gen := setup["generationConfig"].(map[string]any)
	if gen["thinkingConfig"] != nil {
		t.Fatalf("safe setup must omit thinkingConfig, got %v", gen["thinkingConfig"])
	}
	if setup["contextWindowCompression"] != nil || setup["sessionResumption"] != nil {
		t.Fatalf("safe setup must omit compression/resumption: %v", setup)
	}
}

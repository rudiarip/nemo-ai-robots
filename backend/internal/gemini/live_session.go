package gemini

import (
	"context"
	"encoding/base64"
	"encoding/json"
	"errors"
	"fmt"
	"log"
	"net/url"
	"strings"
	"sync"
	"time"

	"github.com/gorilla/websocket"
)

const (
	defaultLiveURL   = "wss://generativelanguage.googleapis.com/ws/google.ai.generativelanguage.v1beta.GenerativeService.BidiGenerateContent"
	defaultLiveModel = "gemini-2.5-flash-native-audio-preview-09-2025"

	// MicSampleRate is what the robot streams up (PCM16 mono).
	MicSampleRate = 16000
	// SpeakerSampleRate is what Gemini Live returns (PCM16 mono).
	SpeakerSampleRate = 24000
)

const liveSystemPrompt = "Kamu adalah Nemo, robot teman meja yang ramah dan ceria. " +
	"Jawab singkat (1-2 kalimat), natural, dalam bahasa yang dipakai pengguna (default Bahasa Indonesia). " +
	"Setiap kali menjawab, panggil fungsi set_emotion sesuai suasana jawabanmu " +
	"(happy, sad, surprised, sleepy, angry, love, suspicious, dizzy). " +
	"Jika pengguna bertanya cuaca, panggil get_weather lalu jelaskan hasilnya. " +
	"Jika pengguna meminta mengganti ekspresi wajah, panggil set_emotion dengan emosi yang diminta."

// SessionHandlers receives events from a live Gemini session.
type SessionHandlers struct {
	// OnAudio is called with raw PCM16 mono @ SpeakerSampleRate.
	OnAudio func(pcm []byte)
	// OnTurnComplete fires when the model finished a reply.
	OnTurnComplete func()
	// OnInterrupted fires when the user barged in and pending audio should be dropped.
	OnInterrupted func()
	// OnToolCall runs a tool and returns the response object for the model.
	OnToolCall func(name string, args map[string]any) map[string]any
	// OnClose fires once when the session ends (err == nil for a normal close).
	OnClose func(err error)
}

// LiveSession is one duplex Gemini Live connection.
type LiveSession struct {
	deviceID string
	conn     *websocket.Conn
	wmu      sync.Mutex
	h        SessionHandlers
	once     sync.Once
	done     chan struct{}
}

func (c *LiveClient) liveModel() string {
	m := strings.TrimSpace(c.Model)
	if m == "" {
		m = defaultLiveModel
	}
	if !strings.HasPrefix(m, "models/") {
		m = "models/" + m
	}
	return m
}

func (c *LiveClient) liveURL() string {
	if c.LiveURL != "" {
		return c.LiveURL
	}
	return defaultLiveURL
}

func toolDeclarations() []map[string]any {
	return []map[string]any{
		{
			"functionDeclarations": []map[string]any{
				{
					"name":        "set_emotion",
					"description": "Ubah ekspresi wajah Nemo di layar OLED agar sesuai dengan suasana jawaban.",
					"parameters": map[string]any{
						"type": "OBJECT",
						"properties": map[string]any{
							"emotion": map[string]any{
								"type": "STRING",
								"enum": []string{"happy", "sad", "surprised", "sleepy", "angry", "love", "suspicious", "dizzy"},
							},
						},
						"required": []string{"emotion"},
					},
				},
				{
					"name":        "get_weather",
					"description": "Ambil cuaca terkini di lokasi Nemo (suhu, kondisi, angin).",
				},
				{
					"name":        "set_display_mode",
					"description": "Ganti tampilan layar: face (wajah), clock (jam), atau weather (cuaca).",
					"parameters": map[string]any{
						"type": "OBJECT",
						"properties": map[string]any{
							"mode": map[string]any{
								"type": "STRING",
								"enum": []string{"face", "clock", "weather"},
							},
						},
						"required": []string{"mode"},
					},
				},
			},
		},
	}
}

// StartSession opens a Gemini Live connection and waits for setupComplete.
func (c *LiveClient) StartSession(ctx context.Context, deviceID string, h SessionHandlers) (*LiveSession, error) {
	if !c.Enabled() {
		return nil, fmt.Errorf("GEMINI_API_KEY not configured")
	}

	dialer := websocket.Dialer{HandshakeTimeout: 10 * time.Second}
	endpoint := c.liveURL()
	if !strings.Contains(endpoint, "key=") {
		sep := "?"
		if strings.Contains(endpoint, "?") {
			sep = "&"
		}
		endpoint += sep + "key=" + url.QueryEscape(c.APIKey)
	}
	conn, resp, err := dialer.DialContext(ctx, endpoint, nil)
	if err != nil {
		if resp != nil {
			return nil, fmt.Errorf("connect gemini live: %v (http %d)", err, resp.StatusCode)
		}
		return nil, fmt.Errorf("connect gemini live: %w", err)
	}

	setup := map[string]any{
		"setup": map[string]any{
			"model": c.liveModel(),
			"generationConfig": map[string]any{
				"responseModalities": []string{"AUDIO"},
			},
			"systemInstruction": map[string]any{
				"parts": []map[string]string{{"text": liveSystemPrompt}},
			},
			"tools": toolDeclarations(),
		},
	}
	_ = conn.SetWriteDeadline(time.Now().Add(5 * time.Second))
	if err := conn.WriteJSON(setup); err != nil {
		conn.Close()
		return nil, fmt.Errorf("gemini setup send: %w", err)
	}

	// Wait for setupComplete (or a close frame carrying the real error reason).
	_ = conn.SetReadDeadline(time.Now().Add(12 * time.Second))
	for {
		_, data, err := conn.ReadMessage()
		if err != nil {
			conn.Close()
			return nil, fmt.Errorf("gemini setup failed (model %s): %w", c.liveModel(), err)
		}
		var m serverMessage
		if json.Unmarshal(data, &m) != nil {
			continue
		}
		if len(m.SetupComplete) > 0 {
			break
		}
	}
	_ = conn.SetReadDeadline(time.Time{})

	s := &LiveSession{deviceID: deviceID, conn: conn, h: h, done: make(chan struct{})}
	go s.readLoop()
	log.Printf("gemini live: session ready device=%s model=%s", deviceID, c.liveModel())
	return s, nil
}

type serverMessage struct {
	SetupComplete json.RawMessage `json:"setupComplete"`
	ServerContent *struct {
		ModelTurn *struct {
			Parts []struct {
				Text       string `json:"text"`
				InlineData *struct {
					MimeType string `json:"mimeType"`
					Data     string `json:"data"`
				} `json:"inlineData"`
			} `json:"parts"`
		} `json:"modelTurn"`
		TurnComplete bool `json:"turnComplete"`
		Interrupted  bool `json:"interrupted"`
	} `json:"serverContent"`
	ToolCall *struct {
		FunctionCalls []struct {
			ID   string         `json:"id"`
			Name string         `json:"name"`
			Args map[string]any `json:"args"`
		} `json:"functionCalls"`
	} `json:"toolCall"`
}

func (s *LiveSession) readLoop() {
	var closeErr error
	defer func() {
		s.once.Do(func() {
			close(s.done)
			s.conn.Close()
		})
		if s.h.OnClose != nil {
			s.h.OnClose(closeErr)
		}
	}()

	for {
		_, data, err := s.conn.ReadMessage()
		if err != nil {
			select {
			case <-s.done:
				// closed locally — normal
			default:
				if !websocket.IsCloseError(err, websocket.CloseNormalClosure, websocket.CloseGoingAway) {
					closeErr = err
				}
			}
			return
		}
		var m serverMessage
		if err := json.Unmarshal(data, &m); err != nil {
			continue
		}

		if sc := m.ServerContent; sc != nil {
			if sc.Interrupted && s.h.OnInterrupted != nil {
				s.h.OnInterrupted()
			}
			if sc.ModelTurn != nil {
				for _, p := range sc.ModelTurn.Parts {
					if p.InlineData == nil || p.InlineData.Data == "" {
						continue
					}
					pcm, err := base64.StdEncoding.DecodeString(p.InlineData.Data)
					if err != nil || len(pcm) == 0 {
						continue
					}
					if s.h.OnAudio != nil {
						s.h.OnAudio(pcm)
					}
				}
			}
			if sc.TurnComplete && s.h.OnTurnComplete != nil {
				s.h.OnTurnComplete()
			}
		}

		if m.ToolCall != nil {
			responses := make([]map[string]any, 0, len(m.ToolCall.FunctionCalls))
			for _, fc := range m.ToolCall.FunctionCalls {
				var out map[string]any
				if s.h.OnToolCall != nil {
					out = s.h.OnToolCall(fc.Name, fc.Args)
				}
				if out == nil {
					out = map[string]any{"ok": true}
				}
				responses = append(responses, map[string]any{
					"id":       fc.ID,
					"name":     fc.Name,
					"response": out,
				})
			}
			if len(responses) > 0 {
				if err := s.writeJSON(map[string]any{
					"toolResponse": map[string]any{"functionResponses": responses},
				}); err != nil {
					closeErr = err
					return
				}
			}
		}
	}
}

func (s *LiveSession) writeJSON(v any) error {
	s.wmu.Lock()
	defer s.wmu.Unlock()
	_ = s.conn.SetWriteDeadline(time.Now().Add(5 * time.Second))
	return s.conn.WriteJSON(v)
}

// SendAudio streams PCM16 mono @ MicSampleRate to the model.
func (s *LiveSession) SendAudio(pcm []byte) error {
	if len(pcm) == 0 {
		return nil
	}
	select {
	case <-s.done:
		return errors.New("session closed")
	default:
	}
	return s.writeJSON(map[string]any{
		"realtimeInput": map[string]any{
			"audio": map[string]any{
				"data":     base64.StdEncoding.EncodeToString(pcm),
				"mimeType": fmt.Sprintf("audio/pcm;rate=%d", MicSampleRate),
			},
		},
	})
}

// Close ends the session (idempotent).
func (s *LiveSession) Close() {
	s.once.Do(func() {
		close(s.done)
		s.wmu.Lock()
		_ = s.conn.SetWriteDeadline(time.Now().Add(time.Second))
		_ = s.conn.WriteMessage(websocket.CloseMessage,
			websocket.FormatCloseMessage(websocket.CloseNormalClosure, ""))
		s.wmu.Unlock()
		s.conn.Close()
	})
}

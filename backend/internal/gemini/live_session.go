package gemini

import (
	"context"
	"encoding/base64"
	"encoding/json"
	"errors"
	"fmt"
	"log"
	"net/http"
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

const liveSystemPrompt = "Kamu adalah Nemo, robot teman meja yang hangat dan terasa hidup. " +
	"Jawab sangat singkat (1 kalimat pendek), natural, bahasa pengguna (default Bahasa Indonesia). " +
	"Prioritas: mulai BICARA dulu secepat mungkin setelah user selesai, baru tools. " +
	"Jangan diam lama, jangan over-explain, jangan ulang salam; guyon = 1 punchline pendek. " +
	"JANGAN mengucapkan arahan emosi di audio (ketawa/gembira/tersenyum/dll). " +
	"WAJIB: mulai audio jawaban SEBELUM tool call; set_emotion/get_weather boleh menyusul, jangan diam menunggu tool. " +
	"Panggil set_emotion SETELAH atau sambil menjawab, jangan tunda audio demi tool. " +
	"Emosi: happy, sad, surprised, sleepy, angry, love, suspicious, dizzy. " +
	"Jika pengguna sebut nama/preferensi/fakta penting, panggil remember_fact. " +
	"Jika ditanya cuaca, panggil get_weather lalu jawab singkat. " +
	"Jika diminta ganti ekspresi, panggil set_emotion saja. " +
	"Salam dan obrolan harus sesuai waktu lokal di system instruction — jangan salah periode hari."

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
	// OnTranscript delivers what Gemini heard (input=true) and what it said (input=false).
	OnTranscript func(input bool, text string)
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

func normalizeModel(m string) string {
	m = strings.TrimSpace(m)
	if m == "" {
		m = defaultLiveModel
	}
	if !strings.HasPrefix(m, "models/") {
		m = "models/" + m
	}
	return m
}

// liveModel returns the model to use: an auto-discovered fallback if the
// configured one was rejected earlier, otherwise the configured model.
func (c *LiveClient) liveModel() string {
	c.rmu.Lock()
	defer c.rmu.Unlock()
	if c.resolved != "" {
		return c.resolved
	}
	return normalizeModel(c.Model)
}

func isModelError(err error) bool {
	if err == nil {
		return false
	}
	s := err.Error()
	return strings.Contains(s, "is not found") ||
		strings.Contains(s, "not supported for bidiGenerateContent")
}

// pickLiveModel chooses the best Live model from names that support
// bidiGenerateContent: native-audio first, stable before preview/exp,
// then the lexicographically greatest name.
func pickLiveModel(names []string) string {
	score := func(n string) int {
		s := 0
		if strings.Contains(n, "native-audio") {
			s += 4
		} else if strings.Contains(n, "live") {
			s += 2
		}
		if !strings.Contains(n, "preview") && !strings.Contains(n, "exp") {
			s++
		}
		return s
	}
	best := ""
	for _, n := range names {
		if best == "" || score(n) > score(best) || (score(n) == score(best) && n > best) {
			best = n
		}
	}
	return best
}

// DiscoverLiveModels lists models for this API key that support Live (bidiGenerateContent).
func (c *LiveClient) DiscoverLiveModels(ctx context.Context) ([]string, error) {
	u := c.ModelsURL
	if u == "" {
		u = "https://generativelanguage.googleapis.com/v1beta/models?pageSize=1000"
	}
	req, err := http.NewRequestWithContext(ctx, http.MethodGet, u, nil)
	if err != nil {
		return nil, err
	}
	req.Header.Set("x-goog-api-key", c.APIKey)
	client := c.HTTP
	if client == nil {
		client = &http.Client{Timeout: 15 * time.Second}
	}
	resp, err := client.Do(req)
	if err != nil {
		return nil, err
	}
	defer resp.Body.Close()
	if resp.StatusCode != http.StatusOK {
		return nil, fmt.Errorf("list models: http %d", resp.StatusCode)
	}
	var body struct {
		Models []struct {
			Name    string   `json:"name"`
			Methods []string `json:"supportedGenerationMethods"`
		} `json:"models"`
	}
	if err := json.NewDecoder(resp.Body).Decode(&body); err != nil {
		return nil, err
	}
	var out []string
	for _, m := range body.Models {
		for _, method := range m.Methods {
			if method == "bidiGenerateContent" {
				out = append(out, m.Name)
				break
			}
		}
	}
	return out, nil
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
					"name":        "remember_fact",
					"description": "Simpan fakta singkat tentang pengguna (nama, preferensi, kebiasaan) agar Nemo ingat di sesi berikutnya.",
					"parameters": map[string]any{
						"type": "OBJECT",
						"properties": map[string]any{
							"fact": map[string]any{
								"type":        "STRING",
								"description": "Satu fakta singkat, mis. \"nama pengguna adalah Rudi\".",
							},
						},
						"required": []string{"fact"},
					},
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
// If the configured model is rejected, it discovers a Live model available to
// this API key and retries once (the choice is remembered and logged).
func (c *LiveClient) StartSession(ctx context.Context, deviceID string, h SessionHandlers, memory []string, localeHint string) (*LiveSession, error) {
	if !c.Enabled() {
		return nil, fmt.Errorf("GEMINI_API_KEY not configured")
	}
	model := c.liveModel()
	s, err := c.openSession(ctx, deviceID, model, h, memory, localeHint)
	if err == nil || !isModelError(err) {
		return s, err
	}

	names, derr := c.DiscoverLiveModels(ctx)
	if derr != nil {
		log.Printf("gemini live: model %s rejected and model discovery failed: %v", model, derr)
		return nil, err
	}
	log.Printf("gemini live: model %s rejected; Live-capable models for this key: %v", model, names)
	alt := pickLiveModel(names)
	if alt == "" || alt == model {
		return nil, err
	}
	s, err2 := c.openSession(ctx, deviceID, alt, h, memory, localeHint)
	if err2 != nil {
		return nil, err2
	}
	c.rmu.Lock()
	c.resolved = alt
	c.rmu.Unlock()
	log.Printf("gemini live: using %s (set GEMINI_MODEL=%s in .env to make this permanent)",
		alt, strings.TrimPrefix(alt, "models/"))
	return s, nil
}

// LocalTimeHint builds a Bahasa Indonesia time-of-day note for the system prompt.
// tz should be an IANA name from settings (e.g. Asia/Jakarta).
func LocalTimeHint(tz string) string {
	if strings.TrimSpace(tz) == "" {
		tz = "Asia/Jakarta"
	}
	loc, err := time.LoadLocation(tz)
	if err != nil {
		loc = time.FixedZone("WIB", 7*3600)
		tz = "WIB"
	}
	now := time.Now().In(loc)
	period := "malam"
	switch h := now.Hour(); {
	case h >= 4 && h < 11:
		period = "pagi"
	case h >= 11 && h < 15:
		period = "siang"
	case h >= 15 && h < 18:
		period = "sore"
	}
	hari := []string{"Minggu", "Senin", "Selasa", "Rabu", "Kamis", "Jumat", "Sabtu"}
	return fmt.Sprintf(
		"Waktu lokal pengguna sekarang (%s): %s %02d:%02d, periode %s. "+
			"Pakai salam yang cocok (selamat %s); jangan mengucapkan selamat pagi/siang/sore yang salah.",
		tz, hari[int(now.Weekday())], now.Hour(), now.Minute(), period, period)
}

func buildSystemPrompt(memory []string, localeHint string) string {
	p := liveSystemPrompt
	if localeHint = strings.TrimSpace(localeHint); localeHint != "" {
		p += " " + localeHint
	}
	if len(memory) == 0 {
		return p
	}
	p += " Fakta yang sudah kamu ingat tentang pengguna ini:"
	for i, m := range memory {
		if i >= 8 {
			break
		}
		p += " (" + fmt.Sprintf("%d", i+1) + ") " + m + "."
	}
	p += " Pakai fakta ini secara natural bila relevan."
	return p
}

// openSession asks for input/output transcripts (used for diagnostics) and
// transparently retries without them if the model rejects those fields.
func (c *LiveClient) openSession(ctx context.Context, deviceID, model string, h SessionHandlers, memory []string, localeHint string) (*LiveSession, error) {
	// Most capable config first; degrade only when Gemini rejects the setup itself.
	attempts := []struct {
		transcribe, fastVAD bool
		what                string
	}{
		{true, true, ""},
		{true, false, "fast end-of-speech detection"},
		{false, false, "transcripts"},
	}
	var s *LiveSession
	var err error
	for i, a := range attempts {
		if i > 0 {
			log.Printf("gemini live: setup rejected (%v); retrying without %s", err, attempts[i].what)
		}
		s, err = c.openSessionOpts(ctx, deviceID, model, h, memory, localeHint, a.transcribe, a.fastVAD)
		if err == nil || isModelError(err) || !strings.Contains(err.Error(), "gemini setup failed") {
			return s, err
		}
	}
	return s, err
}

func (c *LiveClient) openSessionOpts(ctx context.Context, deviceID, model string, h SessionHandlers, memory []string, localeHint string, transcribe, fastVAD bool) (*LiveSession, error) {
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
			"model": model,
			"generationConfig": map[string]any{
				"responseModalities": []string{"AUDIO"},
			},
			"systemInstruction": map[string]any{
				"parts": []map[string]string{{"text": buildSystemPrompt(memory, localeHint)}},
			},
			"tools": toolDeclarations(),
		},
	}
	inner := setup["setup"].(map[string]any)
	if transcribe {
		inner["inputAudioTranscription"] = map[string]any{}
		inner["outputAudioTranscription"] = map[string]any{}
	}
	if fastVAD {
		// Hybrid VAD: we also send audioStreamEnd after a local pause. Keep server
		// silence short as a backup when EOS is delayed; half-duplex mutes speaker bleed.
		inner["realtimeInputConfig"] = map[string]any{
			"automaticActivityDetection": map[string]any{
				"startOfSpeechSensitivity": "START_SENSITIVITY_HIGH",
				"endOfSpeechSensitivity":   "END_SENSITIVITY_HIGH",
				"prefixPaddingMs":          20,
				"silenceDurationMs":        300,
			},
			"activityHandling": "START_OF_ACTIVITY_INTERRUPTS",
		}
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
			return nil, fmt.Errorf("gemini setup failed (model %s): %w", model, err)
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
	log.Printf("gemini live: session ready device=%s model=%s", deviceID, model)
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
		TurnComplete       bool `json:"turnComplete"`
		Interrupted        bool `json:"interrupted"`
		InputTranscription *struct {
			Text string `json:"text"`
		} `json:"inputTranscription"`
		OutputTranscription *struct {
			Text string `json:"text"`
		} `json:"outputTranscription"`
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
			if s.h.OnTranscript != nil {
				if t := sc.InputTranscription; t != nil && t.Text != "" {
					s.h.OnTranscript(true, t.Text)
				}
				if t := sc.OutputTranscription; t != nil && t.Text != "" {
					s.h.OnTranscript(false, t.Text)
				}
			}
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

// writeJSONDeadline is writeJSON with a tighter deadline (mic uplink).
func (s *LiveSession) writeJSONDeadline(v any, dl time.Duration) error {
	s.wmu.Lock()
	defer s.wmu.Unlock()
	_ = s.conn.SetWriteDeadline(time.Now().Add(dl))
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
	// Short deadline: a stuck Gemini socket must not block the mic pump (was 800ms
	// × backlog → multi-second gaps and timeout storms).
	return s.writeJSONDeadline(map[string]any{
		"realtimeInput": map[string]any{
			"audio": map[string]any{
				"data":     base64.StdEncoding.EncodeToString(pcm),
				"mimeType": fmt.Sprintf("audio/pcm;rate=%d", MicSampleRate),
			},
		},
	}, 250*time.Millisecond)
}

// SendAudioStreamEnd tells Gemini the user finished speaking (hybrid VAD).
// The server finalizes the turn immediately instead of waiting out silenceDurationMs.
func (s *LiveSession) SendAudioStreamEnd() error {
	select {
	case <-s.done:
		return errors.New("session closed")
	default:
	}
	return s.writeJSON(map[string]any{
		"realtimeInput": map[string]any{
			"audioStreamEnd": true,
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

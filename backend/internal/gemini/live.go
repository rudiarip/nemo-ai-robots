package gemini

import (
	"bytes"
	"context"
	"encoding/base64"
	"encoding/binary"
	"encoding/json"
	"fmt"
	"io"
	"net/http"
	"strings"
	"sync"
	"time"
)

const defaultTextModel = "gemini-3.1-flash-lite"

// LiveClient talks to Gemini: REST text (Chat/Test) and Live voice sessions
// (see live_session.go).
type LiveClient struct {
	APIKey    string
	Model     string
	LiveURL   string // override for tests; empty = Google endpoint
	ModelsURL string // override for tests; empty = Google models list
	HTTP      *http.Client

	rmu      sync.Mutex
	resolved string // live model found by auto-discovery (when Model is invalid)
}

func New(apiKey, model string) *LiveClient {
	return &LiveClient{
		APIKey: apiKey,
		Model:  model,
		HTTP:   &http.Client{Timeout: 25 * time.Second},
	}
}

func (c *LiveClient) Enabled() bool {
	return c != nil && c.APIKey != ""
}

type TextReply struct {
	Text    string `json:"text"`
	Emotion string `json:"emotion,omitempty"`
}

func (c *LiveClient) textModel() string {
	m := strings.TrimSpace(c.Model)
	if m == "" || strings.Contains(m, "native-audio") {
		return defaultTextModel
	}
	return m
}

// AskText is a non-Live fallback for CMS Chat/Test using the Generative Language REST API.
func (c *LiveClient) AskText(ctx context.Context, prompt string) (TextReply, error) {
	if !c.Enabled() {
		return TextReply{}, fmt.Errorf("GEMINI_API_KEY not configured")
	}
	return c.callGenerateContent(ctx, c.textModel(), prompt)
}

func (c *LiveClient) callGenerateContent(ctx context.Context, model, prompt string) (TextReply, error) {
	url := fmt.Sprintf("https://generativelanguage.googleapis.com/v1beta/models/%s:generateContent", model)

	sys := "You are Nemo, a friendly desk companion robot. Reply concisely in the user's language. " +
		"Always respond with ONLY a single JSON object (no markdown): " +
		`{"text":"<reply>","emotion":"<one of: happy,sad,surprised,sleepy,angry,love,suspicious,dizzy,laugh,bored,shy,scared,cool,cold,wink>"}. ` +
		"Pick emotion that matches the reply mood. If the user asks to change face/emotion, set that emotion and confirm briefly in text."

	payload := map[string]any{
		"systemInstruction": map[string]any{
			"parts": []map[string]string{
				{"text": sys},
			},
		},
		"contents": []map[string]any{
			{
				"role": "user",
				"parts": []map[string]string{
					{"text": prompt},
				},
			},
		},
		"generationConfig": map[string]any{
			"responseMimeType": "application/json",
		},
	}

	body, err := json.Marshal(payload)
	if err != nil {
		return TextReply{}, err
	}

	req, err := http.NewRequestWithContext(ctx, http.MethodPost, url, bytes.NewReader(body))
	if err != nil {
		return TextReply{}, err
	}
	req.Header.Set("Content-Type", "application/json")
	req.Header.Set("x-goog-api-key", c.APIKey)

	client := c.HTTP
	if client == nil {
		client = &http.Client{Timeout: 25 * time.Second}
	}

	resp, err := client.Do(req)
	if err != nil {
		return TextReply{}, fmt.Errorf("gemini request failed: %w", err)
	}
	defer resp.Body.Close()

	raw, err := io.ReadAll(io.LimitReader(resp.Body, 1<<20))
	if err != nil {
		return TextReply{}, fmt.Errorf("read gemini response: %w", err)
	}

	if resp.StatusCode < 200 || resp.StatusCode >= 300 {
		var errResp struct {
			Error struct {
				Message string `json:"message"`
			} `json:"error"`
		}
		msg := strings.TrimSpace(string(raw))
		if json.Unmarshal(raw, &errResp) == nil && errResp.Error.Message != "" {
			msg = errResp.Error.Message
		}
		return TextReply{}, fmt.Errorf("gemini API (%d): %s", resp.StatusCode, msg)
	}

	var genResp struct {
		Candidates []struct {
			Content struct {
				Parts []struct {
					Text string `json:"text"`
				} `json:"parts"`
			} `json:"content"`
		} `json:"candidates"`
	}
	if err := json.Unmarshal(raw, &genResp); err != nil {
		return TextReply{}, fmt.Errorf("decode gemini response: %w", err)
	}

	var out strings.Builder
	if len(genResp.Candidates) > 0 {
		for _, p := range genResp.Candidates[0].Content.Parts {
			out.WriteString(p.Text)
		}
	}
	replyText := strings.TrimSpace(out.String())
	if replyText == "" {
		return TextReply{}, fmt.Errorf("gemini returned an empty reply")
	}

	// Prefer structured JSON {text, emotion}; fall back to plain text + happy.
	var parsed struct {
		Text    string `json:"text"`
		Emotion string `json:"emotion"`
	}
	emotion := "happy"
	text := replyText
	if json.Unmarshal([]byte(replyText), &parsed) == nil && strings.TrimSpace(parsed.Text) != "" {
		text = strings.TrimSpace(parsed.Text)
		if e := normalizeEmotion(parsed.Emotion); e != "" {
			emotion = e
		}
	}

	return TextReply{
		Text:    text,
		Emotion: emotion,
	}, nil
}

func normalizeEmotion(e string) string {
	switch strings.ToLower(strings.TrimSpace(e)) {
	case "happy", "sad", "surprised", "sleepy", "angry", "love", "suspicious", "dizzy",
		"laugh", "bored", "shy", "scared", "cool", "cold", "wink":
		return strings.ToLower(strings.TrimSpace(e))
	default:
		return ""
	}
}

// WakeCheckResult is returned by VerifyWakeWord after transcribing a short standby clip.
type WakeCheckResult struct {
	Transcript string `json:"transcript"`
	Wake       bool   `json:"wake"`
}

func encodePCM16WAV(pcm []byte, sampleRate int) []byte {
	if sampleRate <= 0 {
		sampleRate = MicSampleRate
	}
	dataLen := uint32(len(pcm))
	out := make([]byte, 44+len(pcm))
	copy(out[0:4], "RIFF")
	binary.LittleEndian.PutUint32(out[4:8], 36+dataLen)
	copy(out[8:12], "WAVE")
	copy(out[12:16], "fmt ")
	binary.LittleEndian.PutUint32(out[16:20], 16)                // PCM chunk size
	binary.LittleEndian.PutUint16(out[20:22], 1)                 // PCM format
	binary.LittleEndian.PutUint16(out[22:24], 1)                 // mono
	binary.LittleEndian.PutUint32(out[24:28], uint32(sampleRate))
	binary.LittleEndian.PutUint32(out[28:32], uint32(sampleRate*2)) // byte rate
	binary.LittleEndian.PutUint16(out[32:34], 2)                    // block align
	binary.LittleEndian.PutUint16(out[34:36], 16)                   // bits per sample
	copy(out[36:40], "data")
	binary.LittleEndian.PutUint32(out[40:44], dataLen)
	copy(out[44:], pcm)
	return out
}

func matchesWakePhrase(transcript string, customPhrase string) bool {
	s := strings.ToLower(strings.TrimSpace(transcript))
	s = strings.NewReplacer(",", " ", ".", " ", "!", " ", "?", " ", "-", " ", "'", "", "\"", "").Replace(s)
	s = strings.Join(strings.Fields(s), " ")
	if custom := strings.ToLower(strings.TrimSpace(customPhrase)); custom != "" {
		custom = strings.NewReplacer(",", " ", ".", " ", "!", " ", "?", " ", "-", " ", "'", "", "\"", "").Replace(custom)
		custom = strings.Join(strings.Fields(custom), " ")
		if custom != "" && strings.Contains(s, custom) {
			return true
		}
	}
	for _, p := range []string{
		"halo nemo", "hai nemo", "hallo nemo", "hey nemo", "hello nemo",
		"halo nimo", "hai nimo", "hallo nimo", "hey nimo", "hello nimo",
		"halo memo", "hai memo",
	} {
		if strings.Contains(s, p) {
			return true
		}
	}
	return false
}

// VerifyWakeWord transcribes a short PCM16 mono standby clip via Gemini REST API
// and reports whether the speaker said "Halo Nemo" or "Hai Nemo".
func (c *LiveClient) VerifyWakeWord(ctx context.Context, pcm []byte, sampleRate int) (WakeCheckResult, error) {
	return c.VerifyWakeWordWithPhrase(ctx, pcm, sampleRate, "")
}

// VerifyWakeWordWithPhrase allows an optional per-device wake phrase in addition to default Nemo phrases.
func (c *LiveClient) VerifyWakeWordWithPhrase(ctx context.Context, pcm []byte, sampleRate int, customPhrase string) (WakeCheckResult, error) {
	if !c.Enabled() {
		return WakeCheckResult{}, fmt.Errorf("GEMINI_API_KEY not configured")
	}
	if len(pcm) < 6400 {
		return WakeCheckResult{}, fmt.Errorf("wake clip too short (%d bytes)", len(pcm))
	}
	wav := encodePCM16WAV(pcm, sampleRate)
	url := fmt.Sprintf("https://generativelanguage.googleapis.com/v1beta/models/%s:generateContent", c.textModel())
	extraPhrase := ""
	if cp := strings.TrimSpace(customPhrase); cp != "" {
		extraPhrase = fmt.Sprintf(", atau '%s'", strings.ToLower(cp))
	}
	prompt := "Transkripsikan klip audio pendek Bahasa Indonesia ini secara persis. " +
		`Balas HANYA JSON tanpa markdown: {"transcript":"...","wake":true|false}. ` +
		"Set wake=true HANYA jika pembicara menyapa robot dengan 'halo nemo', 'hai nemo', 'hallo nemo', 'hey nemo', 'hello nemo'" + extraPhrase + ". " +
		"Jika hanya noise, diam, atau ucapan lain, set wake=false."

	payload := map[string]any{
		"contents": []map[string]any{
			{
				"role": "user",
				"parts": []map[string]any{
					{"text": prompt},
					{
						"inlineData": map[string]string{
							"mimeType": "audio/wav",
							"data":     base64.StdEncoding.EncodeToString(wav),
						},
					},
				},
			},
		},
		"generationConfig": map[string]any{
			"responseMimeType": "application/json",
			"temperature":      0,
		},
	}

	body, err := json.Marshal(payload)
	if err != nil {
		return WakeCheckResult{}, err
	}
	req, err := http.NewRequestWithContext(ctx, http.MethodPost, url, bytes.NewReader(body))
	if err != nil {
		return WakeCheckResult{}, err
	}
	req.Header.Set("Content-Type", "application/json")
	req.Header.Set("x-goog-api-key", c.APIKey)

	client := c.HTTP
	if client == nil {
		client = &http.Client{Timeout: 10 * time.Second}
	}
	resp, err := client.Do(req)
	if err != nil {
		return WakeCheckResult{}, fmt.Errorf("wake verify request failed: %w", err)
	}
	defer resp.Body.Close()

	raw, err := io.ReadAll(io.LimitReader(resp.Body, 1<<20))
	if err != nil {
		return WakeCheckResult{}, fmt.Errorf("read wake verify response: %w", err)
	}
	if resp.StatusCode < 200 || resp.StatusCode >= 300 {
		return WakeCheckResult{}, fmt.Errorf("gemini wake verify (%d): %s", resp.StatusCode, strings.TrimSpace(string(raw)))
	}

	var genResp struct {
		Candidates []struct {
			Content struct {
				Parts []struct {
					Text string `json:"text"`
				} `json:"parts"`
			} `json:"content"`
		} `json:"candidates"`
	}
	if err := json.Unmarshal(raw, &genResp); err != nil {
		return WakeCheckResult{}, fmt.Errorf("decode wake verify response: %w", err)
	}
	var out strings.Builder
	if len(genResp.Candidates) > 0 {
		for _, p := range genResp.Candidates[0].Content.Parts {
			out.WriteString(p.Text)
		}
	}
	replyText := strings.TrimSpace(out.String())
	var res WakeCheckResult
	if json.Unmarshal([]byte(replyText), &res) != nil {
		res.Transcript = replyText
	}
	res.Transcript = strings.TrimSpace(res.Transcript)
	// Enforce phrase check locally to avoid false-positive wakes on noise or other speech.
	res.Wake = matchesWakePhrase(res.Transcript, customPhrase)
	return res, nil
}


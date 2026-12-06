package gemini

import (
	"bytes"
	"context"
	"encoding/json"
	"fmt"
	"io"
	"log"
	"net/http"
	"strings"
	"sync"
	"time"
)

const defaultTextModel = "gemini-3.1-flash-lite"

// LiveClient is a scaffold for Gemini Live (BidiGenerateContent) proxying.
// Full duplex WS to Google is wired in a follow-up; this package exposes a
// stable interface the device hub and chat test can call now.
type LiveClient struct {
	APIKey string
	Model  string
	HTTP   *http.Client
	mu     sync.Mutex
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
		`{"text":"<reply>","emotion":"<one of: happy,sad,surprised,sleepy,angry,love,suspicious,dizzy>"}. ` +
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
	case "happy", "sad", "surprised", "sleepy", "angry", "love", "suspicious", "dizzy":
		return strings.ToLower(strings.TrimSpace(e))
	default:
		return ""
	}
}

// Session represents an active Live voice session (placeholder).
type Session struct {
	ID string
}

func (c *LiveClient) StartSession(ctx context.Context, deviceID string) (*Session, error) {
	if !c.Enabled() {
		return nil, fmt.Errorf("GEMINI_API_KEY not configured")
	}
	c.mu.Lock()
	defer c.mu.Unlock()
	log.Printf("gemini: StartSession stub device=%s model=%s", deviceID, c.Model)
	_ = ctx
	return &Session{ID: deviceID}, nil
}

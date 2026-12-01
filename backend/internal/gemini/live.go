package gemini

import (
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"log"
	"net/http"
	"strings"
	"sync"
	"time"
)

const defaultTextModel = "gemini-4-hydrogen"

var fallbackTextModels = []string{
	"gemini-3.8-flash",
	"gemini-3.5-flash",
	"gemini-3.1-flash-lite",
	"gemini-flash-lite-latest",
}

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

type apiError struct {
	Status  int
	Message string
}

func (e *apiError) Error() string {
	return fmt.Sprintf("gemini API (%d): %s", e.Status, e.Message)
}

func (c *LiveClient) textModels() []string {
	primary := strings.TrimSpace(c.Model)
	if primary == "" || strings.Contains(primary, "native-audio") {
		primary = defaultTextModel
	}
	models := []string{primary}
	for _, m := range fallbackTextModels {
		if m != primary {
			models = append(models, m)
		}
	}
	return models
}

// AskText is a non-Live fallback for CMS Chat/Test using the Generative Language REST API.
func (c *LiveClient) AskText(ctx context.Context, prompt string) (TextReply, error) {
	if !c.Enabled() {
		return TextReply{}, fmt.Errorf("GEMINI_API_KEY not configured")
	}

	var lastErr error
	for _, model := range c.textModels() {
		reply, err := c.callGenerateContent(ctx, model, prompt)
		if err == nil {
			return reply, nil
		}
		lastErr = err
		var ae *apiError
		if errors.As(err, &ae) && (ae.Status == http.StatusServiceUnavailable || ae.Status == http.StatusTooManyRequests || ae.Status == http.StatusNotFound) {
			log.Printf("gemini: model=%s unavailable (%d), trying fallback", model, ae.Status)
			continue
		}
		return TextReply{}, err
	}
	return TextReply{}, lastErr
}

func (c *LiveClient) callGenerateContent(ctx context.Context, model, prompt string) (TextReply, error) {
	url := fmt.Sprintf("https://generativelanguage.googleapis.com/v1beta/models/%s:generateContent", model)

	payload := map[string]any{
		"systemInstruction": map[string]any{
			"parts": []map[string]string{
				{"text": "You are Nemo, a friendly and helpful desk companion robot. Reply concisely in the user's language."},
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
		return TextReply{}, &apiError{Status: resp.StatusCode, Message: msg}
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

	return TextReply{
		Text:    replyText,
		Emotion: "happy",
	}, nil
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

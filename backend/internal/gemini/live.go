package gemini

import (
        "context"
        "fmt"
        "log"
        "sync"
)

// LiveClient is a scaffold for Gemini Live (BidiGenerateContent) proxying.
// Full duplex WS to Google is wired in a follow-up; this package exposes a
// stable interface the device hub and chat test can call now.
type LiveClient struct {
        APIKey string
        Model  string
        mu     sync.Mutex
}

func New(apiKey, model string) *LiveClient {
        return &LiveClient{APIKey: apiKey, Model: model}
}

func (c *LiveClient) Enabled() bool {
        return c != nil && c.APIKey != ""
}

type TextReply struct {
        Text    string `json:"text"`
        Emotion string `json:"emotion,omitempty"`
}

// AskText is a simple non-Live fallback for CMS Chat/Test using the Generative Language REST API.
func (c *LiveClient) AskText(ctx context.Context, prompt string) (TextReply, error) {
        if !c.Enabled() {
                return TextReply{}, fmt.Errorf("GEMINI_API_KEY not configured")
        }
        // Scaffold: echo-style stub when Live WS not yet connected.
        // Replace with real generateContent / Live session in next iteration.
        log.Printf("gemini: AskText stub model=%s prompt_len=%d", c.Model, len(prompt))
        _ = ctx
        emotion := "happy"
        return TextReply{
                Text:    "Nemo siap. Gemini Live proxy scaffold aktif — hubungkan audio WS untuk percakapan penuh. Kamu bilang: " + prompt,
                Emotion: emotion,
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

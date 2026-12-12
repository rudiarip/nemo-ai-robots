package gemini

import (
	"strings"
	"testing"
)

func TestLocalTimeHint(t *testing.T) {
	h := LocalTimeHint("Asia/Jakarta")
	if !strings.Contains(h, "Asia/Jakarta") || !strings.Contains(h, "periode") {
		t.Fatalf("hint=%q", h)
	}
	ok := false
	for _, p := range []string{"periode pagi", "periode siang", "periode sore", "periode malam"} {
		if strings.Contains(h, p) {
			ok = true
		}
	}
	if !ok {
		t.Fatalf("missing period in %q", h)
	}
}

func TestBuildSystemPromptLocale(t *testing.T) {
	p := buildSystemPrompt(nil, "Waktu lokal: malam")
	if !strings.Contains(p, "Waktu lokal: malam") {
		t.Fatalf("prompt missing locale: %s", p)
	}
}

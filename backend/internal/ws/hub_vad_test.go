package ws

import "testing"

func TestIsSpeechPostGainLevels(t *testing.T) {
	v := &voiceSession{}
	// Warm noise around post-gain idle (~2000 peak, noiseEMA drifts toward it).
	for i := 0; i < 80; i++ {
		if v.isSpeech(2000) {
			t.Fatalf("idle peak 2000 must not start speech (noiseEMA=%.1f)", v.noiseEMA)
		}
	}
	if v.noiseEMA < 1500 || v.noiseEMA > 2200 {
		t.Fatalf("noiseEMA=%.1f after idle warmup", v.noiseEMA)
	}
	if !v.isSpeech(12000) {
		t.Fatalf("speech peak 12000 should start (noiseEMA=%.1f)", v.noiseEMA)
	}
	v.vadTalking = true
	if !v.isSpeech(9000) {
		t.Fatal("mid utterance should hang")
	}
	if v.isSpeech(2100) {
		t.Fatal("drop to idle peak should leave speech")
	}
}

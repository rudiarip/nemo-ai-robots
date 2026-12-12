package ws

import "testing"

func TestIsSpeechRelativeToNoise(t *testing.T) {
	v := &voiceSession{}
	// Warm the noise floor around idle desk levels from production logs.
	for i := 0; i < 40; i++ {
		if v.isSpeech(400) {
			t.Fatalf("idle peak 400 should not start speech (noiseEMA=%.1f)", v.noiseEMA)
		}
	}
	if v.noiseEMA < 350 || v.noiseEMA > 450 {
		t.Fatalf("noiseEMA=%.1f after idle warmup", v.noiseEMA)
	}
	if !v.isSpeech(580) {
		t.Fatalf("talking peak 580 should start speech (noiseEMA=%.1f)", v.noiseEMA)
	}
	v.vadTalking = true
	if !v.isSpeech(520) {
		t.Fatal("mid utterance should hang")
	}
	if v.isSpeech(410) {
		t.Fatal("drop toward noise should leave speech")
	}
}

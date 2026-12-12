package ws

import (
	"testing"
	"time"
)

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
	// Relative spikes in the 3200–4400 band must NOT start (absolute-only).
	for _, peak := range []int64{3200, 3800, 4400, 4499} {
		if v.isSpeech(peak) {
			t.Fatalf("peak %d must not start speech with absolute-only start", peak)
		}
	}
	if !v.isSpeech(4500) {
		t.Fatalf("peak at vadStartPeak should start (noiseEMA=%.1f)", v.noiseEMA)
	}
	v.vadTalking = false
	if !v.isSpeech(12000) {
		t.Fatalf("speech peak 12000 should start (noiseEMA=%.1f)", v.noiseEMA)
	}
	v.vadTalking = true
	if !v.isSpeech(9000) {
		t.Fatal("mid utterance should hang")
	}
	if !v.isSpeech(2800) {
		t.Fatal("hang peak should keep utterance open")
	}
	if v.isSpeech(2100) {
		t.Fatal("drop to idle peak should leave speech")
	}
}

func TestHoldMicForReply(t *testing.T) {
	v := &voiceSession{}
	if v.holdMicForReply(2000, "dev") {
		t.Fatal("not awaiting: must not hold")
	}

	v.awaitReplyUntil.Store(time.Now().Add(5 * time.Second).UnixNano())
	if !v.holdMicForReply(2000, "dev") {
		t.Fatal("idle during await must hold mic")
	}
	if !v.holdMicForReply(4400, "dev") {
		t.Fatal("sub-start peak during await must still hold")
	}
	if v.holdMicForReply(5000, "dev") {
		t.Fatal("clear absolute speech must resume")
	}
	if v.awaitReplyUntil.Load() != 0 {
		t.Fatal("awaitReplyUntil should clear on barge-in")
	}

	// Timeout path
	v.awaitReplyUntil.Store(time.Now().Add(-time.Millisecond).UnixNano())
	if v.holdMicForReply(2000, "dev") {
		t.Fatal("expired await must resume")
	}
	if v.awaitReplyUntil.Load() != 0 {
		t.Fatal("awaitReplyUntil should clear on timeout")
	}
}

func TestResetVADClearsAwait(t *testing.T) {
	v := &voiceSession{}
	v.vadTalking = true
	v.vadEnded = true
	v.awaitReplyUntil.Store(time.Now().Add(time.Second).UnixNano())
	v.resetVAD()
	if v.vadTalking || v.vadEnded || v.awaitReplyUntil.Load() != 0 {
		t.Fatal("resetVAD must clear talking, ended, and await hold")
	}
}

func TestVadMinSpeechConstant(t *testing.T) {
	if vadMinSpeech < 700*time.Millisecond || vadMinSpeech > 800*time.Millisecond {
		t.Fatalf("vadMinSpeech=%v want 700–800ms to drop short fragments", vadMinSpeech)
	}
	if vadEndDebounce < 1500*time.Millisecond || vadEndDebounce > 2000*time.Millisecond {
		t.Fatalf("vadEndDebounce=%v want 1.5–2s", vadEndDebounce)
	}
	if vadAwaitReply < 6*time.Second || vadAwaitReply > 8*time.Second {
		t.Fatalf("vadAwaitReply=%v want 6–8s", vadAwaitReply)
	}
}

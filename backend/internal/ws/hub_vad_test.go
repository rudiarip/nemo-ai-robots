package ws

import (
	"testing"
	"time"
)

func TestIsSpeechPostGainLevels(t *testing.T) {
	v := &voiceSession{}
	for i := 0; i < 80; i++ {
		if v.isSpeech(2000) {
			t.Fatalf("idle peak 2000 must not start speech (noiseEMA=%.1f)", v.noiseEMA)
		}
	}
	if v.noiseEMA < 1500 || v.noiseEMA > 2200 {
		t.Fatalf("noiseEMA=%.1f after idle warmup", v.noiseEMA)
	}
	for _, peak := range []int64{3200, 5500, 7199} {
		if v.isSpeech(peak) {
			t.Fatalf("peak %d must not start speech (want start >= %.0f)", peak, vadStartPeak)
		}
	}
	if !v.isSpeech(7200) {
		t.Fatalf("peak at vadStartPeak should start (noiseEMA=%.1f)", v.noiseEMA)
	}
	v.vadTalking = true
	if !v.isSpeech(9000) {
		t.Fatal("mid utterance should hang")
	}
	if !v.isSpeech(3000) {
		t.Fatal("hang peak should keep utterance open")
	}
	if v.isSpeech(2100) {
		t.Fatal("drop to idle peak should leave speech")
	}
}

func TestHoldSoftMic(t *testing.T) {
	v := &voiceSession{}
	if v.holdSoftMic(2000, "dev") {
		t.Fatal("not awaiting: must not hold")
	}

	v.awaitReplyUntil.Store(time.Now().Add(5 * time.Second).UnixNano())
	if !v.holdSoftMic(2000, "dev") {
		t.Fatal("idle during await must hold soft mic")
	}
	if !v.holdSoftMic(9000, "dev") {
		t.Fatal("mid noise during await must still hold")
	}
	if !v.holdSoftMic(13000, "dev") {
		t.Fatal("13k must still hold (barge threshold is higher)")
	}
	if v.holdSoftMic(19000, "dev") {
		t.Fatal("barge-in peak must clear hold")
	}
	if v.awaitReplyUntil.Load() != 0 {
		t.Fatal("awaitReplyUntil should clear on barge-in")
	}

	v.awaitReplyUntil.Store(time.Now().Add(-time.Millisecond).UnixNano())
	if v.holdSoftMic(2000, "dev") {
		t.Fatal("expired await must resume")
	}
}

func TestResetVAD(t *testing.T) {
	v := &voiceSession{vadTalking: true, vadEnded: true}
	v.resetVAD()
	if v.vadTalking || v.vadEnded {
		t.Fatal("resetVAD must clear talking and ended")
	}
}

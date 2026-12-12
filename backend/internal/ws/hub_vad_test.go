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
			t.Fatalf("peak %d must not start speech", peak)
		}
	}
	if !v.isSpeech(7200) {
		t.Fatal("peak at vadStartPeak should start")
	}
	v.vadTalking = true
	v.noiseEMA = 2000 // quiet desk; hang ~= vadHangPeak
	if !v.isSpeech(3000) {
		t.Fatal("hang peak should keep utterance open")
	}
	if v.isSpeech(2100) {
		t.Fatal("drop to idle peak should leave speech")
	}
}

func TestHoldIdleMic(t *testing.T) {
	v := &voiceSession{}
	if v.holdIdleMic(2000, "dev") {
		t.Fatal("not awaiting: must not hold")
	}
	v.vadLastEnd = time.Now().Add(-3 * time.Second)
	v.awaitReplyUntil.Store(time.Now().Add(5 * time.Second).UnixNano())
	if !v.holdIdleMic(3000, "dev") {
		t.Fatal("idle during await must hold")
	}
	// Hard barge clears quickly (2 frames).
	_ = v.holdIdleMic(20000, "dev")
	if v.holdIdleMic(20000, "dev") {
		t.Fatal("hard barge must clear gate")
	}
	if v.awaitReplyUntil.Load() != 0 {
		t.Fatal("await should clear on barge")
	}
}

func TestHoldIdleMicKeepsGateOnTimeout(t *testing.T) {
	v := &voiceSession{}
	v.replyPending.Store(true)
	v.vadLastEnd = time.Now().Add(-3 * time.Second) // past eos lockout
	v.awaitReplyUntil.Store(time.Now().Add(-time.Second).UnixNano())
	if !v.holdIdleMic(3500, "dev") {
		t.Fatal("expired await with replyPending must keep holding (no noise flood)")
	}
	if v.awaitReplyUntil.Load() == 0 {
		t.Fatal("deadline should refresh while still awaiting reply")
	}
	// Soft ~8k must NOT reopen (was thrashing EOS↔resume).
	for i := 0; i < 6; i++ {
		if !v.holdIdleMic(8500, "dev") {
			t.Fatal("peak 8500 must stay gated")
		}
	}
	// Sustained soft barge (>= vadBargePeak for vadBargeFrames) reopens.
	var opened bool
	for i := 0; i < vadBargeFrames+1; i++ {
		if !v.holdIdleMic(11000, "dev") {
			opened = true
			break
		}
	}
	if !opened {
		t.Fatal("sustained soft barge must reopen")
	}
}

func TestHoldIdleMicEosLockout(t *testing.T) {
	v := &voiceSession{}
	v.replyPending.Store(true)
	v.vadLastEnd = time.Now() // just EOS'd
	v.awaitReplyUntil.Store(time.Now().Add(5 * time.Second).UnixNano())
	// During lockout, soft barge stays gated.
	for i := 0; i < vadBargeFrames+2; i++ {
		if !v.holdIdleMic(12000, "dev") {
			t.Fatal("soft barge during eos lockout must stay gated")
		}
	}
	// Hard barge allowed after 300 ms settle.
	v.vadLastEnd = time.Now().Add(-400 * time.Millisecond)
	_ = v.holdIdleMic(20000, "dev") // streak 1
	if v.holdIdleMic(20000, "dev") {
		t.Fatal("hard barge should reopen on 2nd frame")
	}
}

func TestResetVAD(t *testing.T) {
	v := &voiceSession{vadTalking: true, vadEnded: true}
	v.resetVAD()
	if v.vadTalking || v.vadEnded {
		t.Fatal("resetVAD must clear talking and ended")
	}
}

func TestHangThresholdCapsRoomNoise(t *testing.T) {
	v := &voiceSession{vadTalking: true, noiseEMA: 3200}
	h := v.hangThreshold()
	if h > vadHangMax+0.1 {
		t.Fatalf("hang=%.0f exceeds cap", h)
	}
	// Desk noise ~3500 must end the utterance (was stuck 10–14s at hang=3000).
	if v.isSpeech(3500) {
		t.Fatalf("peak 3500 should be below hang %.0f", h)
	}
	if !v.isSpeech(5000) {
		t.Fatal("peak 5000 should stay in utterance")
	}
}

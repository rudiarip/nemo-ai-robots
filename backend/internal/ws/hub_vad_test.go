package ws

import (
	"testing"
	"time"
)

func TestIsSpeechRMSLevels(t *testing.T) {
	v := &voiceSession{}
	for i := 0; i < 80; i++ {
		if v.isSpeech(2500, 600) {
			t.Fatalf("idle rms 600 must not start speech (noiseEMA=%.1f)", v.noiseEMA)
		}
	}
	if v.noiseEMA < 400 || v.noiseEMA > 800 {
		t.Fatalf("noiseEMA=%.1f after idle warmup", v.noiseEMA)
	}
	// Soft speech: RMS above adaptive start, even if peak is modest.
	if !v.isSpeech(4000, 1600) {
		t.Fatal("rms 1600 should start speech on a quiet desk")
	}
	v.resetVAD()
	v.noiseEMA = 600
	// Below both RMS start and plosive peak: stay idle.
	if v.isSpeech(4000, 900) {
		t.Fatal("rms 900 below start threshold must not open")
	}
	// Plosive assist: high peak opens even if RMS is mid.
	if !v.isSpeech(int64(vadStartPeak), 900) {
		t.Fatal("plosive peak should start speech")
	}
	v.vadTalking = true
	v.noiseEMA = 600 // hang rms ~= 870
	if !v.isSpeech(2000, 1000) {
		t.Fatal("hang rms should keep utterance open")
	}
	if v.isSpeech(1800, 400) {
		t.Fatal("drop below hang rms/peak should leave speech")
	}
}

func TestPrerollKeepsOnset(t *testing.T) {
	v := &voiceSession{}
	v.pushPreroll([]byte{1, 2})
	v.pushPreroll([]byte{3, 4})
	for i := 0; i < prerollMaxFrames+3; i++ {
		v.pushPreroll([]byte{byte(i), byte(i)})
	}
	if len(v.preroll) != prerollMaxFrames {
		t.Fatalf("preroll len=%d want %d", len(v.preroll), prerollMaxFrames)
	}
	got := v.takePreroll()
	if len(got) != prerollMaxFrames || v.preroll != nil {
		t.Fatalf("takePreroll len=%d leftover=%v", len(got), v.preroll)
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

func TestHoldIdleMicReleasesOnTimeout(t *testing.T) {
	v := &voiceSession{}
	v.replyPending.Store(true)
	v.vadLastEnd = time.Now().Add(-3 * time.Second) // past eos lockout
	v.awaitReplyUntil.Store(time.Now().Add(5 * time.Second).UnixNano())
	// Soft ~8k must NOT reopen while gate is active (was thrashing EOS↔resume).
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
	// Expired awaitReplyUntil must release the gate so the robot never gets stuck in thinking.
	v.replyPending.Store(true)
	v.awaitReplyUntil.Store(time.Now().Add(-time.Second).UnixNano())
	if v.holdIdleMic(3500, "dev") {
		t.Fatal("expired awaitReplyUntil must release gate")
	}
	if v.awaitReplyUntil.Load() != 0 || v.replyPending.Load() {
		t.Fatal("expired await must clear awaitReplyUntil and replyPending")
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
	v.pushPreroll([]byte{1, 2})
	v.resetVAD()
	if v.vadTalking || v.vadEnded || v.preroll != nil {
		t.Fatal("resetVAD must clear talking, ended, and preroll")
	}
}

func TestHangThresholdCapsRoomNoise(t *testing.T) {
	v := &voiceSession{vadTalking: true, noiseEMA: 900}
	h := v.hangThresholdRMS()
	if h > vadHangRMSMax+0.1 {
		t.Fatalf("hang rms=%.0f exceeds cap", h)
	}
	// Desk noise below hang must end; speech energy must stay open.
	if v.isSpeech(2500, 500) {
		t.Fatalf("rms 500 should be below hang %.0f", h)
	}
	if !v.isSpeech(3000, 1200) {
		t.Fatal("rms 1200 should stay in utterance")
	}
}

func TestNoteSpeechOpensAndEnds(t *testing.T) {
	v := &voiceSession{noiseEMA: 500}
	if !v.noteSpeech(6000, 1800, "dev") {
		t.Fatal("first speech frame should report justStarted")
	}
	if !v.vadTalking {
		t.Fatal("vadTalking should be set")
	}
	if v.noteSpeech(6000, 1800, "dev") {
		t.Fatal("continuing speech must not re-report justStarted")
	}
}

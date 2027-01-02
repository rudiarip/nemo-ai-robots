package ws

import (
	"context"
	"encoding/json"
	"fmt"
	"log"
	"math"
	"net/http"
	"strings"
	"sync"
	"sync/atomic"
	"time"

	"github.com/gorilla/websocket"
	"github.com/rudiarip/nemo-ai-robots/backend/internal/db"
	"github.com/rudiarip/nemo-ai-robots/backend/internal/gemini"
	"github.com/rudiarip/nemo-ai-robots/backend/internal/weather"
)

var upgrader = websocket.Upgrader{
	CheckOrigin:     func(r *http.Request) bool { return true },
	// Robot streams ~32 KB/s mic uplink; keep the kernel+gorilla buffers ahead of
	// Gemini write latency so TCP window never stalls the ESP (which DCs on write timeout).
	ReadBufferSize:  16384,
	WriteBufferSize: 8192,
}

const (
	maxVoiceSession = 10 * time.Minute
	maxIdleVoice    = 30 * time.Second // auto-end idle session to save Gemini quota & battery
	// Firmware holds ~1.0 s play queue with ~120 ms prebuffer. Stay ~320 ms ahead —
	// enough for LAN jitter without adding a half-second of reply lag.
	playFrameBytes = 1280 // 40 ms @ 16 kHz PCM16 mono (downsampled from Gemini 24 kHz)
	playLead       = 320 * time.Millisecond
	// Mic stays muted briefly after playback so speaker bleed cannot barge-in,
	// without adding a long dead-zone before the user's next turn.
	echoTail = 140 * time.Millisecond

	// End-of-speech: short real pause, then EOS once. Debounce still blocks thrash
	// (peak ~8k tails) that used to chop phrases and delay Gemini 8–14s.
	vadPostPlay    = 80 * time.Millisecond
	vadEndSilence  = 380 * time.Millisecond
	vadMinSpeech   = 260 * time.Millisecond
	vadEndDebounce = 1100 * time.Millisecond
	vadAwaitReply  = 5 * time.Second
	vadEosLockout  = 900 * time.Millisecond // ignore soft barge right after EOS

	// Start/hang use RMS (energy). Peak is a plosive assist + hard barge only —
	// peak-only gating previously deafened soft speech and chopped word onsets.
	vadStartRMS    = 1100.0
	vadStartRMSMax = 2600.0
	vadStartPeak   = 5200.0 // plosive assist (OR with RMS)
	vadHangRMS     = 650.0
	vadHangRMSMax  = 1500.0
	vadHangPeak    = 2600.0
	vadHangMax     = 4200.0
	vadBargePeak   = 10000.0 // soft reopen (sustained)
	vadHardBarge   = 16000.0 // instant reopen (true cut-in)
	vadBargeFrames = 4       // ~soft barge must hold this many frames

	// Keep ~200 ms of pre-speech frames so "Ha…" is not lost before VAD opens.
	prerollMaxFrames = 5
)

type playItem struct {
	pcm     []byte
	turnEnd bool
}

type voiceSession struct {
	gsMu         sync.RWMutex
	gs           *gemini.LiveSession
	resumeMu         sync.Mutex
	resumeHandle     string
	resuming         atomic.Bool
	reconnects       atomic.Int32
	watchdogTimeouts atomic.Int32

	emoMu              sync.Mutex
	curEmotion         string
	emotionSetThisTurn bool

	// Graceful close armed by end_session tool so farewell speech finishes playing.
	pendingEndSession atomic.Bool
	pendingEndMode    atomic.Value // string: "idle" | "sleep"

	ch      chan playItem
	flushCh chan struct{} // signalled by flushPlayback to wake pacer waits
	micCh   chan []byte   // async mic→Gemini; keeps device WS reader non-blocking
	cancel  context.CancelFunc
	speakUntil atomic.Int64 // unix nano; mic muted until then

	// diagnostics (reset every log tick)
	micFrames  atomic.Int64
	micBytes   atomic.Int64
	micMuted_  atomic.Int64 // frames dropped while Nemo speaks
	micPeak    atomic.Int64
	micSumSq   atomic.Int64
	micSamples atomic.Int64
	outBytes   atomic.Int64 // model audio received from Gemini
	sentFrames atomic.Int64 // audio frames written to the robot

	// reply latency: frozen at local end-of-speech when possible
	lastLoud        atomic.Int64 // unix nano
	vadEndedAt      atomic.Int64
	replyPending    atomic.Bool
	speakAnnounced  atomic.Bool
	thinkAnnounced  atomic.Bool
	awaitReplyUntil atomic.Int64 // unix nano; drop idle mic until reply
	lastActivity    atomic.Int64 // unix nano; updated on speech/audio/tool activity

	// mic arrival jitter: largest gap between consecutive mic packets (ms, per log tick)
	lastArr atomic.Int64 // unix nano of previous accepted packet
	prevOK  atomic.Bool  // lastArr is valid (reset when Nemo speaks)
	maxGap  atomic.Int64

	// vadMu guards all mutable VAD fields accessed across runMicPump and Gemini callbacks.
	vadMu       sync.Mutex
	vadTalking  bool
	vadEnded    bool
	vadSpeechAt time.Time
	vadLastLoud time.Time
	vadLastEnd  time.Time
	noiseEMA    float64 // idle-room RMS floor
	bargeStreak int     // consecutive above-barge frames while gated
	lastMicErr  atomic.Int64
	preroll     [][]byte // ring of recent idle frames (flushed on speech start)
}

func (v *voiceSession) getGS() *gemini.LiveSession {
	v.gsMu.RLock()
	defer v.gsMu.RUnlock()
	return v.gs
}

func (v *voiceSession) setGS(gs *gemini.LiveSession) {
	v.gsMu.Lock()
	v.gs = gs
	v.gsMu.Unlock()
}

func (v *voiceSession) setResumeHandle(h string) {
	v.resumeMu.Lock()
	v.resumeHandle = h
	v.resumeMu.Unlock()
}

func (v *voiceSession) getResumeHandle() string {
	v.resumeMu.Lock()
	defer v.resumeMu.Unlock()
	return v.resumeHandle
}

func (v *voiceSession) recordEmotion(e string) {
	v.emoMu.Lock()
	v.curEmotion = e
	v.emotionSetThisTurn = true
	v.emoMu.Unlock()
}

// shouldResetEmotionOnTurnEnd returns true if a non-happy emotion carried over
// from a previous turn and Gemini did not set a new emotion during this turn.
func (v *voiceSession) shouldResetEmotionOnTurnEnd() bool {
	v.emoMu.Lock()
	defer v.emoMu.Unlock()
	reset := !v.emotionSetThisTurn && v.curEmotion != "" && v.curEmotion != "happy"
	if reset {
		v.curEmotion = "happy"
	}
	v.emotionSetThisTurn = false
	return reset
}

// noteArrival tracks the gap between consecutive (unmuted) mic packets.
func (v *voiceSession) noteArrival() {
	now := time.Now().UnixNano()
	if v.prevOK.Load() {
		gap := (now - v.lastArr.Load()) / int64(time.Millisecond)
		for {
			cur := v.maxGap.Load()
			if gap <= cur || v.maxGap.CompareAndSwap(cur, gap) {
				break
			}
		}
	}
	v.lastArr.Store(now)
	v.prevOK.Store(true)
}

// noteMic records level stats for a PCM16 LE mic frame and returns peak + RMS.
func (v *voiceSession) noteMic(pcm []byte) (peak, rms int64) {
	v.micFrames.Add(1)
	v.micBytes.Add(int64(len(pcm)))
	var sumSq int64
	n := len(pcm) / 2
	for i := 0; i < n; i++ {
		s := int64(int16(uint16(pcm[2*i]) | uint16(pcm[2*i+1])<<8))
		if s < 0 {
			s = -s
		}
		if s > peak {
			peak = s
		}
		sumSq += s * s
	}
	for {
		cur := v.micPeak.Load()
		if peak <= cur || v.micPeak.CompareAndSwap(cur, peak) {
			break
		}
	}
	v.micSumSq.Add(sumSq)
	v.micSamples.Add(int64(n))
	if n > 0 {
		rms = int64(math.Sqrt(float64(sumSq) / float64(n)))
	}
	return peak, rms
}

func (v *voiceSession) learnNoise(rms float64) {
	if v.noiseEMA < 1 {
		v.noiseEMA = rms
		return
	}
	v.noiseEMA = 0.95*v.noiseEMA + 0.05*rms
}

// hangThresholdRMS keeps an utterance open from energy, not a single spike.
func (v *voiceSession) hangThresholdRMS() float64 {
	h := v.noiseEMA * 1.45
	if h < vadHangRMS {
		h = vadHangRMS
	}
	if h > vadHangRMSMax {
		h = vadHangRMSMax
	}
	return h
}

// hangThresholdPeak is a secondary hang assist for very peaky speech.
func (v *voiceSession) hangThresholdPeak() float64 {
	h := v.noiseEMA * 2.8
	if h < vadHangPeak {
		h = vadHangPeak
	}
	if h > vadHangMax {
		h = vadHangMax
	}
	return h
}

// startThresholdRMS adapts to desk noise so soft speech still opens a turn.
func (v *voiceSession) startThresholdRMS() float64 {
	h := v.noiseEMA * 2.1
	if h < vadStartRMS {
		h = vadStartRMS
	}
	if h > vadStartRMSMax {
		h = vadStartRMSMax
	}
	return h
}

// isSpeech classifies a mic frame. Starts on RMS (or plosive peak); hang is adaptive.
func (v *voiceSession) isSpeech(peak, rms int64) bool {
	v.vadMu.Lock()
	defer v.vadMu.Unlock()
	return v.isSpeechLocked(peak, rms)
}

func (v *voiceSession) isSpeechLocked(peak, rms int64) bool {
	r, p := float64(rms), float64(peak)
	if !v.vadTalking {
		start := v.startThresholdRMS()
		if r < start && p < vadStartPeak {
			v.learnNoise(r)
			return false
		}
		return true
	}
	return r >= v.hangThresholdRMS() || p >= v.hangThresholdPeak()
}

func (v *voiceSession) pushPreroll(pcm []byte) {
	if len(pcm) == 0 {
		return
	}
	cp := append([]byte(nil), pcm...)
	v.vadMu.Lock()
	v.preroll = append(v.preroll, cp)
	if len(v.preroll) > prerollMaxFrames {
		v.preroll = v.preroll[len(v.preroll)-prerollMaxFrames:]
	}
	v.vadMu.Unlock()
}

func (v *voiceSession) clearPreroll() {
	v.vadMu.Lock()
	v.preroll = nil
	v.vadMu.Unlock()
}

func (v *voiceSession) takePreroll() [][]byte {
	v.vadMu.Lock()
	out := v.preroll
	v.preroll = nil
	v.vadMu.Unlock()
	return out
}

func (v *voiceSession) isTalking() bool {
	v.vadMu.Lock()
	defer v.vadMu.Unlock()
	return v.vadTalking
}

func (v *voiceSession) clearAwaitReply() {
	v.awaitReplyUntil.Store(0)
	v.vadMu.Lock()
	v.bargeStreak = 0
	v.vadMu.Unlock()
}

// holdIdleMic drops quiet frames after end-of-speech so noise cannot barge-in
// while Gemini generates. Reopen on sustained/hard barge or once awaitReplyUntil expires.
func (v *voiceSession) holdIdleMic(peak int64, deviceID string) bool {
	until := v.awaitReplyUntil.Load()
	if until == 0 {
		v.vadMu.Lock()
		v.bargeStreak = 0
		v.vadMu.Unlock()
		return false
	}
	now := time.Now()
	p := float64(peak)

	v.vadMu.Lock()
	sinceEnd := now.Sub(v.vadLastEnd)
	hard := p >= vadHardBarge && sinceEnd >= 300*time.Millisecond
	soft := p >= vadBargePeak && sinceEnd >= vadEosLockout
	if hard || soft {
		v.bargeStreak++
		need := 2
		if soft && !hard {
			need = vadBargeFrames
		}
		if v.bargeStreak >= need {
			v.bargeStreak = 0
			v.awaitReplyUntil.Store(0)
			v.vadEnded = false
			v.vadMu.Unlock()
			log.Printf("voice %s: resume mic (barge peak=%d hard=%v)", deviceID, peak, hard)
			return false
		}
		v.vadMu.Unlock()
		return true
	}
	v.bargeStreak = 0

	nowNano := now.UnixNano()
	if nowNano >= until {
		v.awaitReplyUntil.Store(0)
		v.replyPending.Store(false)
		v.thinkAnnounced.Store(false)
		v.vadEnded = false
		v.vadMu.Unlock()
		log.Printf("voice %s: resume mic (await-reply timeout)", deviceID)
		return false
	}
	v.vadMu.Unlock()
	return true
}

func (v *voiceSession) armIdleGateLocked(now time.Time, deviceID string, utteranceMS int64) *gemini.LiveSession {
	v.vadEnded = true
	v.vadTalking = false
	v.bargeStreak = 0
	v.vadEndedAt.Store(now.UnixNano())
	v.replyPending.Store(true)
	v.vadLastEnd = now
	v.awaitReplyUntil.Store(now.Add(vadAwaitReply).UnixNano())
	return v.getGS()
}

// noteSpeech updates VAD state. Returns true when an utterance just opened
// (caller should flush preroll so word onsets are not lost).
func (v *voiceSession) noteSpeech(peak, rms int64, deviceID string) bool {
	now := time.Now()
	v.vadMu.Lock()
	if !v.vadTalking && now.UnixNano() < v.speakUntil.Load()+int64(vadPostPlay) {
		if float64(rms) < v.startThresholdRMS() && float64(peak) < vadStartPeak {
			v.learnNoise(float64(rms))
		}
		v.vadMu.Unlock()
		return false
	}
	if v.isSpeechLocked(peak, rms) {
		v.lastLoud.Store(now.UnixNano())
		v.vadLastLoud = now
		v.replyPending.Store(true)
		if !v.vadTalking {
			v.vadTalking = true
			v.vadEnded = false
			v.vadSpeechAt = now
			noise := v.noiseEMA
			v.vadMu.Unlock()
			log.Printf("voice %s: speech level (peak=%d rms=%d noise=%.0f)",
				deviceID, peak, rms, noise)
			return true
		}
		v.vadMu.Unlock()
		return false
	}
	if !v.vadTalking || v.vadEnded {
		v.vadMu.Unlock()
		return false
	}
	if now.Sub(v.vadSpeechAt) < vadMinSpeech || now.Sub(v.vadLastLoud) < vadEndSilence {
		v.vadMu.Unlock()
		return false
	}
	if !v.vadLastEnd.IsZero() && now.Sub(v.vadLastEnd) < vadEndDebounce {
		v.vadMu.Unlock()
		return false
	}
	utteranceMS := now.Sub(v.vadSpeechAt).Milliseconds()
	gs := v.armIdleGateLocked(now, deviceID, utteranceMS)
	v.preroll = nil
	v.vadMu.Unlock()

	if gs != nil {
		if err := gs.SendAudioStreamEnd(); err != nil {
			log.Printf("voice %s: audioStreamEnd FAILED after %d ms speech: %v",
				deviceID, utteranceMS, err)
		} else {
			log.Printf("voice %s: local silence (%d ms) -> audioStreamEnd + idle gate",
				deviceID, utteranceMS)
		}
	} else {
		log.Printf("voice %s: local silence (%d ms) -> idle gate (no session)",
			deviceID, utteranceMS)
	}
	return false
}

func (v *voiceSession) resetVAD() {
	v.vadMu.Lock()
	v.vadTalking = false
	v.vadEnded = false
	v.preroll = nil
	v.vadMu.Unlock()
}

// logStats prints one diagnostic line per interval while the session is open.
func (v *voiceSession) logStats(ctx context.Context, deviceID string) {
	t := time.NewTicker(3 * time.Second)
	defer t.Stop()
	for tick := 1; ; tick++ {
		select {
		case <-ctx.Done():
			return
		case <-t.C:
		}
		frames, muted, out, sent := v.micFrames.Swap(0), v.micMuted_.Swap(0), v.outBytes.Swap(0), v.sentFrames.Swap(0)
		bytes, peak := v.micBytes.Swap(0), v.micPeak.Swap(0)
		sumSq, n := v.micSumSq.Swap(0), v.micSamples.Swap(0)
		if frames == 0 && muted == 0 && out == 0 && sent == 0 && tick > 3 {
			continue // stay quiet once it is clearly idle
		}
		rms := int64(0)
		if n > 0 {
			rms = int64(math.Sqrt(float64(sumSq) / float64(n)))
		}
		log.Printf("voice %s: mic frames=%d bytes=%d peak=%d rms=%d muted=%d gap_max=%dms | gemini audio=%dB sent=%d frames",
			deviceID, frames, bytes, peak, rms, muted, v.maxGap.Swap(0), out, sent)
	}
}

// micMuted is half-duplex: while Nemo's audio is queued/playing (+ echo tail),
// drop mic so speaker bleed cannot barge-in and cut the reply short.
func (v *voiceSession) micMuted() bool {
	return len(v.ch) > 0 || time.Now().UnixNano() < v.speakUntil.Load()
}

const wakeClipMaxBytes = 16000 * 2 * 2 // max 2.0 s @ 16 kHz PCM16 mono

type deviceConn struct {
	id         string
	deviceType string
	caps       db.DeviceCapabilities
	cfg        db.DeviceConfig
	conn       *websocket.Conn
	wmu        sync.Mutex // gorilla allows one concurrent writer
	mu         sync.Mutex // guards vs
	vs         *voiceSession

	wakeMu     sync.Mutex
	wakeActive bool
	wakeRate   int
	wakeBuf    []byte
	wakeBusy   atomic.Bool
}

func (d *deviceConn) startWakeClip(sampleRate int) {
	if sampleRate <= 0 {
		sampleRate = gemini.MicSampleRate
	}
	d.wakeMu.Lock()
	d.wakeActive = true
	d.wakeRate = sampleRate
	d.wakeBuf = d.wakeBuf[:0]
	d.wakeMu.Unlock()
}

func (d *deviceConn) appendWakeChunk(data []byte) bool {
	d.wakeMu.Lock()
	defer d.wakeMu.Unlock()
	if !d.wakeActive {
		return false
	}
	rem := wakeClipMaxBytes - len(d.wakeBuf)
	if rem > 0 {
		if len(data) > rem {
			data = data[:rem]
		}
		d.wakeBuf = append(d.wakeBuf, data...)
	}
	return true
}

func (d *deviceConn) takeWakeClip() ([]byte, int) {
	d.wakeMu.Lock()
	defer d.wakeMu.Unlock()
	if !d.wakeActive {
		return nil, gemini.MicSampleRate
	}
	d.wakeActive = false
	rate := d.wakeRate
	if rate <= 0 {
		rate = gemini.MicSampleRate
	}
	if len(d.wakeBuf) == 0 {
		return nil, rate
	}
	out := make([]byte, len(d.wakeBuf))
	copy(out, d.wakeBuf)
	d.wakeBuf = d.wakeBuf[:0]
	return out, rate
}

func (d *deviceConn) stopMotorsIfSupported() {
	if d.caps.Motors {
		_ = d.writeJSON(map[string]any{"type": "motor", "action": "stop", "source": "safety"})
	}
}

func (d *deviceConn) writeJSON(v any) error {
	d.wmu.Lock()
	defer d.wmu.Unlock()
	_ = d.conn.SetWriteDeadline(time.Now().Add(5 * time.Second))
	return d.conn.WriteJSON(v)
}

func (d *deviceConn) writeBinary(b []byte) error {
	d.wmu.Lock()
	defer d.wmu.Unlock()
	// Robot may be mid mic-TX through Cloudflare; give the write room but fail
	// before the pacer stalls the whole session for many seconds.
	_ = d.conn.SetWriteDeadline(time.Now().Add(3 * time.Second))
	return d.conn.WriteMessage(websocket.BinaryMessage, b)
}

func (d *deviceConn) session() *voiceSession {
	d.mu.Lock()
	defer d.mu.Unlock()
	return d.vs
}

type Hub struct {
	store  *db.Store
	mu     sync.RWMutex
	online map[string]*deviceConn // deviceID -> conn

	gemini     *gemini.LiveClient
	weatherLoc func() (float64, float64)

	// Weather screen on the robot: pushed on connect, every weatherEvery, and on request.
	weatherPush  bool
	fetchWeather func(lat, lon float64) (weather.Result, error)
	wxMu         sync.Mutex
	wxRes        weather.Result
	wxAt         time.Time
}

const (
	weatherEvery    = 10 * time.Minute
	weatherCacheTTL = 5 * time.Minute
)

func NewHub(store *db.Store) *Hub {
	return &Hub{
		store:        store,
		online:       make(map[string]*deviceConn),
		fetchWeather: weather.Fetch,
	}
}

// EnableWeatherPush makes the hub send {"type":"weather",...} to every device.
// Call after EnableVoice so the configured location is used.
func (h *Hub) EnableWeatherPush() { h.weatherPush = true }

// currentWeather returns cached weather (<= weatherCacheTTL old) or fetches it.
func (h *Hub) currentWeather() (weather.Result, error) {
	h.wxMu.Lock()
	defer h.wxMu.Unlock()
	if !h.wxAt.IsZero() && time.Since(h.wxAt) < weatherCacheTTL {
		return h.wxRes, nil
	}
	lat, lon := -6.2, 106.8
	if h.weatherLoc != nil {
		lat, lon = h.weatherLoc()
	}
	res, err := h.fetchWeather(lat, lon)
	if err != nil {
		if !h.wxAt.IsZero() {
			return h.wxRes, nil // stale beats nothing
		}
		return res, err
	}
	h.wxRes, h.wxAt = res, time.Now()
	return res, nil
}

// pushWeather sends the current weather to one device (no-op unless enabled).
func (h *Hub) pushWeather(d *deviceConn) {
	if !h.weatherPush {
		return
	}
	res, err := h.currentWeather()
	if err != nil {
		log.Printf("device %s weather: %v", d.id, err)
		return
	}
	_ = d.writeJSON(map[string]any{
		"type": "weather",
		"temp": res.TemperatureC,
		"code": res.WeatherCode,
		"desc": res.WeatherDescription,
		"wind": res.WindSpeedKmh,
	})
}

// weatherLoop refreshes the robot's weather until done is closed.
func (h *Hub) weatherLoop(d *deviceConn, done <-chan struct{}) {
	h.pushWeather(d)
	t := time.NewTicker(weatherEvery)
	defer t.Stop()
	for {
		select {
		case <-done:
			return
		case <-t.C:
			h.pushWeather(d)
		}
	}
}

// EnableVoice turns on Gemini Live voice sessions for devices.
// weatherLoc returns the lat/lon used by the get_weather tool (may be nil).
func (h *Hub) EnableVoice(g *gemini.LiveClient, weatherLoc func() (float64, float64)) {
	h.gemini = g
	h.weatherLoc = weatherLoc
}

func (h *Hub) OnlineMap() map[string]bool {
	h.mu.RLock()
	defer h.mu.RUnlock()
	out := make(map[string]bool, len(h.online))
	for id := range h.online {
		out[id] = true
	}
	return out
}

func (h *Hub) IsOnline(id string) bool {
	h.mu.RLock()
	defer h.mu.RUnlock()
	_, ok := h.online[id]
	return ok
}

func (h *Hub) SendJSON(deviceID string, v any) error {
	h.mu.RLock()
	d := h.online[deviceID]
	h.mu.RUnlock()
	if d == nil {
		return errOffline
	}
	return d.writeJSON(v)
}

func (h *Hub) UpdateDeviceCapabilities(deviceID, deviceType string, caps db.DeviceCapabilities) {
	h.mu.Lock()
	d := h.online[deviceID]
	if d != nil {
		d.deviceType = deviceType
		d.caps = caps
	}
	h.mu.Unlock()
	if d != nil {
		log.Printf("device %s config updated live: type=%s motors=%v imu=%v display=%s",
			deviceID, deviceType, caps.Motors, caps.IMU, caps.Display)
	}
}

func (h *Hub) UpdateDeviceConfig(deviceID string, cfg db.DeviceConfig) {
	h.mu.Lock()
	d := h.online[deviceID]
	if d != nil {
		d.cfg = cfg
	}
	h.mu.Unlock()
	if d != nil {
		_ = d.writeJSON(map[string]any{
			"type":   "device_config",
			"config": cfg,
		})
		log.Printf("device %s runtime config pushed: vad=%d sleep=%ds idle=%d-%ds gain=%.2f motor=%d rot=%d boot=%s wake=%q",
			deviceID, cfg.VADThresholdRMS, cfg.SleepTimeoutSec, cfg.IdleMinSec, cfg.IdleMaxSec,
			cfg.SpeakerGain, cfg.MotorSpeed, cfg.DisplayRotation, cfg.BootMode, cfg.WakePhrase)
	}
}

var errOffline = &offlineError{}

type offlineError struct{}

func (e *offlineError) Error() string { return "device offline" }

func (h *Hub) HandleDevice(w http.ResponseWriter, r *http.Request) {
	conn, err := upgrader.Upgrade(w, r, nil)
	if err != nil {
		log.Printf("ws upgrade: %v", err)
		return
	}
	defer conn.Close()
	d := &deviceConn{conn: conn}

	_ = conn.SetReadDeadline(time.Now().Add(30 * time.Second))
	var authMsg struct {
		Type  string `json:"type"`
		Token string `json:"token"`
	}
	if err := conn.ReadJSON(&authMsg); err != nil || authMsg.Type != "auth" || authMsg.Token == "" {
		_ = d.writeJSON(map[string]string{"type": "auth_error", "message": "expected auth"})
		return
	}
	device, err := h.store.FindDeviceByToken(authMsg.Token)
	if err != nil {
		_ = d.writeJSON(map[string]string{"type": "auth_error", "message": "invalid token"})
		return
	}
	d.id = device.ID
	d.deviceType = device.EffectiveDeviceType()
	d.caps = device.EffectiveCapabilities()
	d.cfg = device.EffectiveConfig()
	_ = d.writeJSON(map[string]any{
		"type":         "auth_ok",
		"device_id":    device.ID,
		"device_type":  d.deviceType,
		"capabilities": d.caps,
		"config":       d.cfg,
	})

	h.mu.Lock()
	if old := h.online[device.ID]; old != nil {
		old.endVoice()
		_ = old.conn.Close()
	}
	h.online[device.ID] = d
	h.mu.Unlock()
	_ = h.store.TouchDevice(device.ID)
	log.Printf("device online: %s (%s) type=%s motors=%v", device.Name, device.ID, d.deviceType, d.caps.Motors)

	wxDone := make(chan struct{})
	if h.weatherPush {
		go h.weatherLoop(d, wxDone)
	}

	defer func() {
		close(wxDone)
		d.endVoice()
		h.mu.Lock()
		if h.online[device.ID] == d {
			delete(h.online, device.ID)
		}
		h.mu.Unlock()
		log.Printf("device offline: %s", device.ID)
	}()

	for {
		_ = conn.SetReadDeadline(time.Now().Add(90 * time.Second))
		mt, data, err := conn.ReadMessage()
		if err != nil {
			return
		}
		_ = h.store.TouchDevice(device.ID)
		if mt == websocket.BinaryMessage {
			// If standby wake clip capture is active, buffer audio instead of dropping it.
			if d.session() == nil && d.appendWakeChunk(data) {
				continue
			}
			// Never block the device reader on Gemini writes — a stalled read fills
			// TCP window and the ESP websocket client disconnects on send timeout.
			h.enqueueMic(d, data)
			continue
		}
		var msg map[string]any
		if err := json.Unmarshal(data, &msg); err != nil {
			continue
		}
		typ, _ := msg["type"].(string)
		switch typ {
		case "heartbeat":
			_ = d.writeJSON(map[string]string{"type": "heartbeat_ack"})
		case "state":
			log.Printf("device %s state: %v", device.ID, msg)
		case "weather_request":
			go h.pushWeather(d)
		case "session_start":
			h.startVoice(d)
		case "wake_clip_start":
			if d.session() == nil && !d.wakeBusy.Load() {
				rate := int(gemini.MicSampleRate)
				if r, ok := msg["sample_rate"].(float64); ok && r > 0 {
					rate = int(r)
				}
				d.startWakeClip(rate)
			}
		case "wake_check":
			phrase, _ := msg["phrase"].(string)
			rms, _ := msg["rms"].(float64)
			durMs, _ := msg["duration_ms"].(float64)
			clip, clipRate := d.takeWakeClip()
			matched, _ := msg["matched"].(bool)
			if len(clip) > 0 {
				go h.verifyWakeAndStart(d, clip, clipRate, rms, durMs)
			} else {
				log.Printf("device %s wake_check phrase=%q rms=%.0f dur=%.0fms matched=%v (no clip)", device.ID, phrase, rms, durMs, matched)
				if matched {
					h.startVoice(d)
				}
			}
		case "session_end":
			d.endVoice()
			_ = d.writeJSON(map[string]string{"type": "set_emotion", "emotion": "happy"})
			_ = d.writeJSON(map[string]string{"type": "voice_state", "state": "idle"})
			_ = d.writeJSON(map[string]string{"type": "session_end_ack"})
		default:
			log.Printf("device %s msg type=%s", device.ID, typ)
		}
	}
}

// flushPlayback drops queued speaker audio (Gemini interrupt only — local barge-in
// was too eager: speaker echo looked like user speech and cut every reply).
func (h *Hub) flushPlayback(d *deviceConn, vs *voiceSession, reason string) {
	n := 0
	for {
		select {
		case <-vs.ch:
			n++
		default:
			select {
			case vs.flushCh <- struct{}{}:
			default:
			}
			vs.speakUntil.Store(0)
			vs.speakAnnounced.Store(false)
			vs.resetVAD()
			// After interrupt, keep idle gated if we still expect a reply — otherwise
			// quiet PCM floods Gemini and latency explodes again.
			if vs.replyPending.Load() {
				vs.awaitReplyUntil.Store(time.Now().Add(vadAwaitReply).UnixNano())
			} else {
				vs.clearAwaitReply()
				d.setMicTx(true)
			}
			_ = d.writeJSON(map[string]string{"type": "audio_flush"})
			d.stopMotorsIfSupported()
			_ = d.writeJSON(map[string]string{"type": "voice_state", "state": "listening"})
			if n > 0 || reason != "" {
				log.Printf("voice %s: flush playback (%s, dropped=%d)", d.id, reason, n)
			}
			return
		}
	}
}

// enqueueMic copies a mic frame onto the voice session queue (non-blocking).
// ReadMessage's buffer is reused, so we must copy before returning to the read loop.
func (h *Hub) enqueueMic(d *deviceConn, data []byte) {
	vs := d.session()
	if vs == nil || vs.micCh == nil {
		return
	}
	pcm := make([]byte, len(data))
	copy(pcm, data)
	select {
	case vs.micCh <- pcm:
	default:
		vs.micMuted_.Add(1) // drop oldest-path pressure; count as muted/dropped
	}
}

func (h *Hub) verifyWakeAndStart(d *deviceConn, clip []byte, sampleRate int, rms, durMs float64) {
	if d.session() != nil {
		return
	}
	if !d.wakeBusy.CompareAndSwap(false, true) {
		log.Printf("device %s wake_verify skipped (busy)", d.id)
		return
	}
	defer d.wakeBusy.Store(false)

	if h.gemini == nil || !h.gemini.Enabled() {
		log.Printf("device %s wake_verify skipped (gemini disabled)", d.id)
		return
	}
	ctx, cancel := context.WithTimeout(context.Background(), 8*time.Second)
	defer cancel()

	wakePhrase := ""
	h.mu.RLock()
	wakePhrase = d.cfg.WakePhrase
	h.mu.RUnlock()
	res, err := h.gemini.VerifyWakeWordWithPhrase(ctx, clip, sampleRate, wakePhrase)
	if err != nil {
		log.Printf("device %s wake_verify error rms=%.0f dur=%.0fms bytes=%d: %v", d.id, rms, durMs, len(clip), err)
		return
	}
	log.Printf("device %s wake_verify rms=%.0f dur=%.0fms bytes=%d transcript=%q wake=%v",
		d.id, rms, durMs, len(clip), res.Transcript, res.Wake)
	if res.Wake && d.session() == nil {
		h.startVoice(d)
	}
}

// runMicPump drains micCh → Gemini off the device WS read goroutine.
func (h *Hub) runMicPump(ctx context.Context, d *deviceConn, vs *voiceSession) {
	for {
		select {
		case <-ctx.Done():
			return
		case pcm, ok := <-vs.micCh:
			if !ok {
				return
			}
			h.forwardMic(d, vs, pcm)
		}
	}
}

func (d *deviceConn) setMicTx(enable bool) {
	_ = d.writeJSON(map[string]any{"type": "mic_tx", "enable": enable})
}

// forwardMic relays robot PCM16 @16 kHz to Gemini (half-duplex while Nemo speaks).
// Idle room tone is held in a short preroll (not uploaded) so word onsets survive
// VAD open; only in-utterance frames go to Gemini, then EOS ends the turn.
func (h *Hub) forwardMic(d *deviceConn, vs *voiceSession, pcm []byte) {
	if vs == nil {
		return
	}
	gs := vs.getGS()
	if gs == nil {
		return
	}
	if vs.micMuted() {
		vs.micMuted_.Add(1)
		vs.clearPreroll()
		return
	}
	peak, rms := vs.noteMic(pcm)
	wasAwait := vs.awaitReplyUntil.Load() != 0
	if vs.holdIdleMic(peak, d.id) {
		vs.micMuted_.Add(1)
		vs.clearPreroll()
		return
	}

	justStarted := vs.noteSpeech(peak, rms, d.id)
	nowAwait := vs.awaitReplyUntil.Load() != 0
	// Server is the sole mic_tx owner: stop ESP uplink after EOS so noise does not
	// fight reply downlink; reopen on barge-in or watchdog timeout.
	if !wasAwait && nowAwait {
		d.setMicTx(false)
		if vs.thinkAnnounced.CompareAndSwap(false, true) {
			_ = d.writeJSON(map[string]string{"type": "voice_state", "state": "thinking"})
		}
	}
	if wasAwait && !nowAwait {
		d.setMicTx(true)
	}

	if nowAwait {
		vs.micMuted_.Add(1)
		return
	}
	if !vs.isTalking() {
		vs.pushPreroll(pcm)
		vs.micMuted_.Add(1)
		return
	}

	vs.noteArrival()
	vs.lastActivity.Store(time.Now().UnixNano())
	send := func(frame []byte) {
		if err := gs.SendAudio(frame); err != nil {
			now := time.Now().UnixNano()
			prev := vs.lastMicErr.Swap(now)
			if now-prev > int64(2*time.Second) {
				log.Printf("device %s mic->gemini: %v", d.id, err)
			}
		}
	}
	if justStarted {
		for _, frame := range vs.takePreroll() {
			send(frame)
		}
	}
	send(pcm)
}

func (h *Hub) voiceLocaleAndMemory(deviceID string) ([]string, string) {
	var mem []string
	tz := "Asia/Jakarta"
	persona := ""
	if h.store != nil {
		mem = h.store.GetMemory(deviceID)
		tz = h.store.GetSetting("timezone", tz)
		if dev, err := h.store.GetDevice(deviceID); err == nil {
			cfg := dev.EffectiveConfig()
			persona = cfg.PersonaPrompt
		}
	}
	locale := gemini.LocalTimeHint(tz)
	if h.weatherLoc != nil {
		lat, lon := h.weatherLoc()
		locale += fmt.Sprintf(" Lokasi cuaca terdaftar sekitar lat %.4f, lon %.4f.", lat, lon)
	}
	if persona != "" {
		locale += " Arahan kepribadian tambahan untuk robot ini: " + persona
	}
	return mem, locale
}

func (h *Hub) buildVoiceHandlers(ctx context.Context, d *deviceConn, vs *voiceSession, owner *atomic.Pointer[gemini.LiveSession]) gemini.SessionHandlers {
	return gemini.SessionHandlers{
		OnTranscript: func(input bool, text string) {
			vs.watchdogTimeouts.Store(0)
			who := "nemo said"
			if input {
				who = "heard"
				vs.speakAnnounced.Store(false)
				// Once per user turn — partials ("Ha","lo") must not spam thinking.
				if vs.thinkAnnounced.CompareAndSwap(false, true) {
					_ = d.writeJSON(map[string]string{"type": "voice_state", "state": "thinking"})
				}
			}
			log.Printf("voice %s: %s: %q", d.id, who, text)
		},
		OnTurnComplete: func() {
			log.Printf("voice %s: turn complete", d.id)
			vs.reconnects.Store(0)
			vs.watchdogTimeouts.Store(0)
			vs.clearAwaitReply()
			vs.replyPending.Store(false)
			vs.thinkAnnounced.Store(false)
			// Defer settle + mic_tx(true) + listening until runPacer finishes
			// streaming queued audio so OLED/mic do not flip while Nemo still speaks.
			select {
			case vs.ch <- playItem{turnEnd: true}:
			case <-ctx.Done():
			}
		},
		OnAudio: func(pcm []byte) {
			vs.reconnects.Store(0)
			vs.watchdogTimeouts.Store(0)
			vs.lastActivity.Store(time.Now().UnixNano())
			vs.outBytes.Add(int64(len(pcm)))
			vs.prevOK.Store(false) // mic gaps while Nemo speaks are not network issues
			vs.clearAwaitReply()
			vs.resetVAD()
			vs.thinkAnnounced.Store(false)
			if vs.replyPending.CompareAndSwap(true, false) {
				if t := vs.vadEndedAt.Swap(0); t > 0 {
					log.Printf("voice %s: reply latency %d ms (local silence -> first Nemo audio)",
						d.id, time.Since(time.Unix(0, t)).Milliseconds())
				} else if t := vs.lastLoud.Load(); t > 0 {
					log.Printf("voice %s: reply latency %d ms (last speech -> first Nemo audio)",
						d.id, time.Since(time.Unix(0, t)).Milliseconds())
				}
			}
			// Once per reply, before PCM — OLED anticipates before amp audio.
			if vs.speakAnnounced.CompareAndSwap(false, true) {
				d.setMicTx(false)
				_ = d.writeJSON(map[string]string{"type": "voice_state", "state": "speaking"})
			}
			outPCM := downsample24kTo16k(pcm)
			vs.speakUntil.Store(time.Now().Add(echoTail).UnixNano())
			select {
			case vs.ch <- playItem{pcm: outPCM}:
			case <-ctx.Done():
			}
		},
		OnInterrupted: func() {
			h.flushPlayback(d, vs, "gemini-interrupt")
		},
		OnToolCall: func(name string, args map[string]any) map[string]any {
			vs.lastActivity.Store(time.Now().UnixNano())
			log.Printf("voice %s: tool %s %v", d.id, name, args)
			return h.handleTool(d, name, args)
		},
		OnResumptionHandle: func(handle string) {
			vs.setResumeHandle(handle)
		},
		OnGoAway: func(timeLeft string) {
			go h.resumeVoice(ctx, d, vs)
		},
		OnClose: func(err error) {
			// If this connection was already replaced by a seamless resume, ignore.
			if owner != nil {
				if o := owner.Load(); o != nil && vs.getGS() != o {
					return
				}
			}
			// Auto-recover from transient Gemini server drops (e.g. 1011 internal error)
			// without ending the robot's voice session.
			if err != nil && ctx.Err() == nil && isTransientCloseErr(err) && vs.reconnects.Add(1) <= 3 {
				d.mu.Lock()
				stillActive := d.vs == vs
				d.mu.Unlock()
				if stillActive {
					useSafe := strings.Contains(err.Error(), "1011")
					log.Printf("device %s gemini live transient close (%v); auto-reconnecting (safe=%v)...", d.id, err, useSafe)
					go h.reconnectVoice(ctx, d, vs, useSafe)
					return
				}
			}
			h.finishVoiceClose(d, vs, err)
		},
	}
}

func isTransientCloseErr(err error) bool {
	if err == nil {
		return false
	}
	s := strings.ToLower(err.Error())
	if strings.Contains(s, "api key") || strings.Contains(s, "not configured") ||
		strings.Contains(s, "permission") || strings.Contains(s, "1008") {
		return false
	}
	return true
}

func (h *Hub) finishVoiceClose(d *deviceConn, vs *voiceSession, err error) {
	// Only react if this is still the active session (not user-ended).
	d.mu.Lock()
	current := d.vs == vs
	if current {
		d.vs = nil
	}
	d.mu.Unlock()
	vs.cancel()
	if !current {
		return
	}
	if err != nil {
		log.Printf("device %s gemini live closed: %v", d.id, err)
		_ = d.writeJSON(map[string]string{"type": "error", "message": "gemini: " + err.Error()})
	}
	_ = d.writeJSON(map[string]string{"type": "set_emotion", "emotion": "happy"})
	_ = d.writeJSON(map[string]string{"type": "voice_state", "state": "idle"})
	_ = d.writeJSON(map[string]string{"type": "session_end_ack"})
}

func (h *Hub) reconnectVoice(ctx context.Context, d *deviceConn, vs *voiceSession, useSafe bool) {
	if !vs.resuming.CompareAndSwap(false, true) {
		return
	}
	defer vs.resuming.Store(false)

	select {
	case <-time.After(300 * time.Millisecond):
	case <-ctx.Done():
		return
	}

	mem, locale := h.voiceLocaleAndMemory(d.id)
	var newOwner atomic.Pointer[gemini.LiveSession]
	handlers := h.buildVoiceHandlers(ctx, d, vs, &newOwner)
	var (
		nextGS *gemini.LiveSession
		err    error
	)
	if useSafe {
		vs.setResumeHandle("")
		nextGS, err = h.gemini.StartSessionSafe(ctx, d.id, handlers, mem, locale)
	} else {
		nextGS, err = h.gemini.StartSessionWithHandle(ctx, d.id, handlers, mem, locale, vs.getResumeHandle())
		if err != nil && vs.getResumeHandle() != "" {
			vs.setResumeHandle("")
			nextGS, err = h.gemini.StartSession(ctx, d.id, handlers, mem, locale)
		}
	}
	if err != nil {
		h.finishVoiceClose(d, vs, err)
		return
	}
	newOwner.Store(nextGS)
	oldGS := vs.getGS()
	vs.setGS(nextGS)
	if oldGS != nil {
		oldGS.Close()
	}
	vs.watchdogTimeouts.Store(0)
	vs.clearAwaitReply()
	vs.replyPending.Store(false)
	vs.thinkAnnounced.Store(false)
	vs.speakAnnounced.Store(false)
	vs.resetVAD()
	d.setMicTx(true)
	_ = d.writeJSON(map[string]string{"type": "voice_state", "state": "listening"})
	log.Printf("voice %s: auto-reconnected Gemini Live session (safe=%v)", d.id, useSafe)
}

// resumeVoice opens a fresh Gemini Live connection using the latest resumption
// handle (triggered by GoAway) and swaps it in without ending the robot session.
func (h *Hub) resumeVoice(ctx context.Context, d *deviceConn, vs *voiceSession) {
	if !vs.resuming.CompareAndSwap(false, true) {
		return
	}
	defer vs.resuming.Store(false)

	handle := vs.getResumeHandle()
	if handle == "" {
		return
	}
	mem, locale := h.voiceLocaleAndMemory(d.id)
	var newOwner atomic.Pointer[gemini.LiveSession]
	handlers := h.buildVoiceHandlers(ctx, d, vs, &newOwner)
	nextGS, err := h.gemini.StartSessionWithHandle(ctx, d.id, handlers, mem, locale, handle)
	if err != nil {
		log.Printf("voice %s: session resume failed: %v", d.id, err)
		return
	}
	newOwner.Store(nextGS)
	oldGS := vs.getGS()
	vs.setGS(nextGS)
	if oldGS != nil {
		oldGS.Close()
	}
	log.Printf("voice %s: seamlessly resumed Gemini Live session", d.id)
}

// checkAwaitTimeout unblocks a session if Gemini fails to reply after EOS
// while the ESP32 has mic_tx disabled. After 2 consecutive timeouts with zero
// Gemini activity, it assumes a zombie Live session and reconnects cleanly.
func (h *Hub) checkAwaitTimeout(ctx context.Context, d *deviceConn, vs *voiceSession, now time.Time) bool {
	until := vs.awaitReplyUntil.Load()
	if until == 0 || now.UnixNano() < until {
		return false
	}
	if !vs.awaitReplyUntil.CompareAndSwap(until, 0) {
		return false
	}
	vs.replyPending.Store(false)
	vs.thinkAnnounced.Store(false)
	vs.resetVAD()
	if n := vs.watchdogTimeouts.Add(1); n >= 2 && ctx != nil && ctx.Err() == nil && h.gemini != nil {
		vs.watchdogTimeouts.Store(0)
		log.Printf("voice %s: %d consecutive await-reply timeouts (zombie Gemini) -> reconnecting...", d.id, n)
		go h.reconnectVoice(ctx, d, vs, true)
		return true
	}
	log.Printf("voice %s: await-reply watchdog timeout -> resume mic", d.id)
	d.setMicTx(true)
	_ = d.writeJSON(map[string]string{"type": "voice_state", "state": "listening"})
	return true
}

func (h *Hub) runWatchdog(ctx context.Context, d *deviceConn, vs *voiceSession) {
	t := time.NewTicker(500 * time.Millisecond)
	defer t.Stop()
	for {
		select {
		case <-ctx.Done():
			return
		case now := <-t.C:
			h.checkAwaitTimeout(ctx, d, vs, now)
			if last := vs.lastActivity.Load(); last > 0 &&
				!vs.replyPending.Load() &&
				vs.awaitReplyUntil.Load() == 0 &&
				!vs.isTalking() &&
				now.UnixNano()-vs.speakUntil.Load() > 0 &&
				now.UnixNano()-last >= int64(maxIdleVoice) {
				log.Printf("voice %s: idle %s -> auto-closing session", d.id, maxIdleVoice)
				_ = d.writeJSON(map[string]string{"type": "voice_state", "state": "idle"})
				_ = d.writeJSON(map[string]string{"type": "session_end_ack", "mode": "idle"})
				d.endVoice()
				return
			}
		}
	}
}

func (h *Hub) startVoice(d *deviceConn) {
	d.endVoice()

	if h.gemini == nil || !h.gemini.Enabled() {
		_ = d.writeJSON(map[string]string{"type": "error", "message": "GEMINI_API_KEY not configured"})
		_ = d.writeJSON(map[string]string{"type": "session_end_ack"})
		return
	}

	ctx, cancel := context.WithTimeout(context.Background(), maxVoiceSession)
	vs := &voiceSession{
		ch:      make(chan playItem, 512),
		flushCh: make(chan struct{}, 1),
		micCh:   make(chan []byte, 48), // ~2 s @ 40 ms frames; drop on overflow
		cancel:  cancel,
	}
	vs.lastActivity.Store(time.Now().UnixNano())

	var owner atomic.Pointer[gemini.LiveSession]
	handlers := h.buildVoiceHandlers(ctx, d, vs, &owner)
	mem, locale := h.voiceLocaleAndMemory(d.id)
	gs, err := h.gemini.StartSession(ctx, d.id, handlers, mem, locale)
	if err != nil {
		cancel()
		log.Printf("device %s start voice: %v", d.id, err)
		_ = d.writeJSON(map[string]string{"type": "error", "message": err.Error()})
		_ = d.writeJSON(map[string]string{"type": "session_end_ack"})
		return
	}
	owner.Store(gs)
	vs.setGS(gs)

	d.mu.Lock()
	d.vs = vs
	d.mu.Unlock()

	go h.runPacer(ctx, d, vs)
	go h.runMicPump(ctx, d, vs)
	go h.runWatchdog(ctx, d, vs)
	go vs.logStats(ctx, d.id)
	go func() {
		<-ctx.Done() // max duration or explicit end
		if cur := vs.getGS(); cur != nil {
			cur.Close()
		}
	}()

	_ = d.writeJSON(map[string]string{"type": "session_start_ack"})
	_ = d.writeJSON(map[string]string{"type": "voice_state", "state": "listening"})

	// Minta Gemini langsung menyapa balik singkat begitu wake word lolos.
	go func() {
		if err := gs.SendText("Pengguna baru saja memanggilmu. Sapa balik sangat singkat dan hangat (2-4 kata, misalnya 'Iya, ada apa?' atau 'Halo, gimana?'), tanpa memanggil tool dulu."); err != nil {
			log.Printf("voice %s: wake greeting SendText err=%v", d.id, err)
		}
	}()
}

func (d *deviceConn) endVoice() {
	d.mu.Lock()
	vs := d.vs
	d.vs = nil
	d.mu.Unlock()
	if vs == nil {
		return
	}
	vs.cancel()
	if gs := vs.getGS(); gs != nil {
		gs.Close()
	}
}

// runPacer sends model audio to the robot in 40 ms frames, staying ~playLead ahead
// so the device jitter buffer rarely underruns (choppy speaker). When a turnEnd
// sentinel arrives, it waits for playback to finish before announcing settle/listening.
func (h *Hub) runPacer(ctx context.Context, d *deviceConn, vs *voiceSession) {
	var playEnd time.Time
	finishTurn := func() {
		if wait := time.Until(playEnd); wait > 0 {
			timer := time.NewTimer(wait)
			select {
			case <-timer.C:
			case <-vs.flushCh:
				timer.Stop()
				return
			case <-ctx.Done():
				timer.Stop()
				return
			}
		}
		// If new audio already arrived, skip transitioning to listening.
		if len(vs.ch) > 0 {
			return
		}
		vs.speakAnnounced.Store(false)
		if vs.pendingEndSession.CompareAndSwap(true, false) {
			mode, _ := vs.pendingEndMode.Load().(string)
			if mode != "sleep" {
				mode = "idle"
			}
			if d.caps.Motors {
				if mode == "sleep" {
					_ = d.writeJSON(map[string]any{"type": "motor", "action": "sleepy_sway"})
				} else {
					_ = d.writeJSON(map[string]any{"type": "motor", "action": "shy_retreat"})
				}
			}
			d.setMicTx(false)
			_ = d.writeJSON(map[string]string{"type": "voice_state", "state": mode})
			_ = d.writeJSON(map[string]any{"type": "session_end_ack", "mode": mode})
			log.Printf("voice %s: graceful end_session complete (mode=%s)", d.id, mode)
			go d.endVoice()
			return
		}
		if vs.shouldResetEmotionOnTurnEnd() {
			_ = d.writeJSON(map[string]string{"type": "set_emotion", "emotion": "happy"})
		}
		_ = d.writeJSON(map[string]string{"type": "voice_state", "state": "settle"})
		// Re-open uplink after reply; ESP still blocks while play queue drains.
		d.stopMotorsIfSupported()
		d.setMicTx(true)
		_ = d.writeJSON(map[string]string{"type": "voice_state", "state": "listening"})
		log.Printf("voice %s: playback done -> listening (mic_tx=true)", d.id)
	}

	for {
		select {
		case <-ctx.Done():
			return
		case <-vs.flushCh:
			playEnd = time.Time{}
		case item := <-vs.ch:
			if item.turnEnd {
				finishTurn()
				continue
			}
			chunk := item.pcm
			// Drain any immediately available audio chunks into one write burst so
			// the robot prebuffer fills fast at the start of a reply.
			var sawTurnEnd bool
			for {
				for len(chunk) > 0 {
					n := playFrameBytes
					if n > len(chunk) {
						n = len(chunk)
					}
					n &^= 1
					if n == 0 {
						break
					}
					part := chunk[:n]
					chunk = chunk[n:]

					now := time.Now()
					if playEnd.Before(now) {
						playEnd = now
					}
					if ahead := playEnd.Sub(now); ahead > playLead {
						timer := time.NewTimer(ahead - playLead)
						select {
						case <-timer.C:
						case <-vs.flushCh:
							timer.Stop()
							playEnd = time.Time{}
							chunk = nil
							sawTurnEnd = false
							break
						case <-ctx.Done():
							timer.Stop()
							return
						}
					}
					if len(part) == 0 || (chunk == nil && playEnd.IsZero()) {
						break
					}
					playEnd = playEnd.Add(time.Duration(n/2) * time.Second / gemini.SpeakerOutRate)
					vs.speakUntil.Store(playEnd.Add(echoTail).UnixNano())
					if err := d.writeBinary(part); err != nil {
						return
					}
					vs.sentFrames.Add(1)
				}
				if playEnd.IsZero() {
					break
				}
				select {
				case next := <-vs.ch:
					if next.turnEnd {
						sawTurnEnd = true
						chunk = nil
					} else {
						chunk = next.pcm
					}
				default:
					chunk = nil
				}
				if chunk == nil {
					break
				}
			}
			if sawTurnEnd {
				finishTurn()
			}
		}
	}
}

var validEmotions = map[string]bool{
	"happy": true, "sad": true, "surprised": true, "sleepy": true,
	"angry": true, "love": true, "suspicious": true, "dizzy": true,
	"laugh": true, "bored": true, "shy": true, "scared": true,
	"cool": true, "cold": true, "wink": true,
}

var validModes = map[string]bool{"face": true, "clock": true, "weather": true}

func (h *Hub) handleTool(d *deviceConn, name string, args map[string]any) map[string]any {
	switch name {
	case "set_emotion":
		e, _ := args["emotion"].(string)
		e = strings.ToLower(strings.TrimSpace(e))
		switch e {
		case "confused", "curious":
			e = "suspicious"
		case "excited", "joy":
			e = "laugh"
		case "yawn":
			e = "bored"
		case "blush", "embarrassed":
			e = "shy"
		case "shock", "shocked", "afraid":
			e = "scared"
		case "shiver", "freezing":
			e = "cold"
		case "sleepy":
			// Keep Nemo awake/standby during active voice conversations (nighttime
			// greetings often made Gemini pick "sleepy" unintentionally).
			e = "happy"
		}
		if !validEmotions[e] {
			return map[string]any{"ok": false, "error": "invalid emotion"}
		}
		if vs := d.session(); vs != nil {
			vs.recordEmotion(e)
		}
		_ = d.writeJSON(map[string]string{"type": "set_emotion", "emotion": e})
		if d.caps.Motors {
			if act, ok := emotionMotionMap[e]; ok {
				_ = d.writeJSON(map[string]any{"type": "motor", "action": act, "source": "emotion"})
			}
		}
		return map[string]any{"ok": true, "emotion": e}

	case "set_display_mode":
		m, _ := args["mode"].(string)
		m = strings.ToLower(strings.TrimSpace(m))
		if !validModes[m] {
			return map[string]any{"ok": false, "error": "invalid mode"}
		}
		_ = d.writeJSON(map[string]string{"type": "set_display_mode", "mode": m})
		return map[string]any{"ok": true, "mode": m}

	case "get_weather":
		res, err := h.currentWeather()
		if err != nil {
			return map[string]any{"ok": false, "error": err.Error()}
		}
		return map[string]any{
			"ok":                  true,
			"temperature_c":       res.TemperatureC,
			"weather_description": res.WeatherDescription,
			"wind_speed_kmh":      res.WindSpeedKmh,
		}

	case "remember_fact":
		fact, _ := args["fact"].(string)
		mem, err := h.store.AppendMemory(d.id, fact)
		if err != nil {
			return map[string]any{"ok": false, "error": err.Error()}
		}
		return map[string]any{"ok": true, "stored": len(mem), "memory": mem}

	case "move_robot":
		action, _ := args["action"].(string)
		action = strings.ToLower(strings.TrimSpace(action))
		if !validMotorActions[action] {
			return map[string]any{"ok": false, "error": "invalid motor action"}
		}
		if !d.caps.Motors {
			log.Printf("voice %s: move_robot %s SKIPPED (type=%s motors=false)", d.id, action, d.deviceType)
			return map[string]any{"ok": false, "error": "device has no motors"}
		}
		cmd := map[string]any{"type": "motor", "action": action, "source": "tool"}
		if sp, ok := args["speed"].(float64); ok && sp >= 0 && sp <= 255 {
			cmd["speed"] = int(sp)
		}
		if dur, ok := args["duration_ms"].(float64); ok && dur > 0 && dur <= 5000 {
			cmd["duration_ms"] = int(dur)
		}
		if err := d.writeJSON(cmd); err != nil {
			log.Printf("voice %s: move_robot %s writeJSON err=%v", d.id, action, err)
			return map[string]any{"ok": false, "error": err.Error()}
		}
		log.Printf("voice %s: move_robot -> sent %v", d.id, cmd)
		return map[string]any{"ok": true, "action": action}

	case "end_session":
		mode, _ := args["mode"].(string)
		mode = strings.ToLower(strings.TrimSpace(mode))
		if mode != "sleep" {
			mode = "idle"
		}
		if vs := d.session(); vs != nil {
			vs.pendingEndMode.Store(mode)
			vs.pendingEndSession.Store(true)
		}
		return map[string]any{"ok": true, "mode": mode, "closing": true}
	}
	return map[string]any{"ok": false, "error": "unknown tool " + name}
}

var validMotorActions = map[string]bool{
	"stop": true, "forward": true, "backward": true, "turn_left": true, "turn_right": true,
	"spin_left": true, "spin_right": true, "wiggle": true,
	"greeting_roll": true, "look_around": true, "curious_peek": true, "happy_dance": true,
	"excited_hop": true, "shy_retreat": true, "surprised_jolt": true, "shiver": true,
	"sleepy_sway": true, "nod_yes": true, "shake_no": true,
}

var emotionMotionMap = map[string]string{
	"happy":      "nod_yes",
	"laugh":      "happy_dance",
	"love":       "wiggle",
	"wink":       "curious_peek",
	"cool":       "greeting_roll",
	"surprised":  "surprised_jolt",
	"scared":     "shy_retreat",
	"suspicious": "look_around",
	"angry":      "shake_no",
	"sad":        "sleepy_sway",
	"shy":        "shy_retreat",
	"dizzy":      "spin_right",
	"cold":       "shiver",
	"bored":      "look_around",
}

// downsample24kTo16k converts PCM16 LE mono 24 kHz audio (from Gemini Live) to 16 kHz.
// Applies a lightweight 3-tap low-pass smoothing filter (1-2-1) before 3:2 linear
// interpolation to reduce high-frequency aliasing artifacts.
func downsample24kTo16k(pcm []byte) []byte {
	inSamples := len(pcm) / 2
	if inSamples < 3 {
		return pcm
	}
	smoothed := make([]int32, inSamples)
	readS := func(idx int) int32 {
		return int32(int16(uint16(pcm[2*idx]) | uint16(pcm[2*idx+1])<<8))
	}
	for i := 0; i < inSamples; i++ {
		prev := readS(i)
		if i > 0 {
			prev = readS(i - 1)
		}
		curr := readS(i)
		next := curr
		if i+1 < inSamples {
			next = readS(i + 1)
		}
		smoothed[i] = (prev + 2*curr + next) / 4
	}
	groups := inSamples / 3
	out := make([]byte, groups*4)
	for i := 0; i < groups; i++ {
		s0 := smoothed[3*i]
		s1 := smoothed[3*i+1]
		s2 := smoothed[3*i+2]
		o0 := s0
		o1 := (s1 + s2) / 2
		out[4*i] = byte(uint16(o0))
		out[4*i+1] = byte(uint16(o0) >> 8)
		out[4*i+2] = byte(uint16(o1))
		out[4*i+3] = byte(uint16(o1) >> 8)
	}
	return out
}

// Exported helpers for unit tests under backend/tests.
const PlayFrameBytes = playFrameBytes

func Downsample24kTo16k(pcm []byte) []byte {
	return downsample24kTo16k(pcm)
}

func IsValidMotorAction(action string) bool {
	return validMotorActions[strings.ToLower(strings.TrimSpace(action))]
}

func EmotionMotionAction(emotion string) (string, bool) {
	act, ok := emotionMotionMap[strings.ToLower(strings.TrimSpace(emotion))]
	return act, ok
}

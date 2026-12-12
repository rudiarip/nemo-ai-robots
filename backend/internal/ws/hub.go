package ws

import (
	"context"
	"encoding/json"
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
	ReadBufferSize:  4096,
	WriteBufferSize: 4096,
}

const (
	maxVoiceSession = 10 * time.Minute
	// Firmware play queue holds 24 frames (~1 s) behind a ~80 ms jitter buffer; send
	// 40 ms frames and stay ~350 ms ahead of real time so Wi-Fi/tunnel hiccups are absorbed
	// without padding the start of every reply.
	playFrameBytes = 1920 // 40 ms @ 24 kHz PCM16 mono
	playLead       = 350 * time.Millisecond
	// Mic stays muted after playback so speaker bleed cannot barge-in / re-open turns.
	echoTail = 450 * time.Millisecond

	// Hybrid turn-end: local silence → audioStreamEnd, then soft-gate mic until reply
	// (or one nudge). Opening mic too early let idle noise delay Gemini another 5–7s.
	vadPostPlay    = 550 * time.Millisecond
	vadEndSilence  = 250 * time.Millisecond // snappier turn-end
	vadMinSpeech   = 450 * time.Millisecond
	vadEndDebounce = 700 * time.Millisecond
	vadAwaitReply  = 8 * time.Second
	vadStartPeak   = 7200.0
	vadHangPeak    = 3000.0
	vadBargePeak   = 18000.0 // don't clear gate on ordinary loud speech mid-wait
)

type voiceSession struct {
	gs         *gemini.LiveSession
	ch         chan []byte
	cancel     context.CancelFunc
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

	// reply latency: frozen at local end-of-speech (or last loud) → first model audio
	lastLoud       atomic.Int64 // unix nano
	vadEndedAt     atomic.Int64 // unix nano when we sent audioStreamEnd
	replyPending   atomic.Bool
	speakAnnounced atomic.Bool // true after voice_state=speaking for this reply
	thinkAnnounced atomic.Bool
	awaitNudged    atomic.Bool // one re-EOS if still waiting after first await window

	// After EOS, drop soft mic until reply / real barge-in / final timeout.
	awaitReplyUntil atomic.Int64 // unix nano; 0 = not gating

	// mic arrival jitter: largest gap between consecutive mic packets (ms, per log tick)
	lastArr atomic.Int64 // unix nano of previous accepted packet
	prevOK  atomic.Bool  // lastArr is valid (reset when Nemo speaks)
	maxGap  atomic.Int64

	// Local VAD (device mic path while unmuted).
	vadTalking  bool
	vadEnded    bool
	vadSpeechAt time.Time
	vadLastLoud time.Time
	vadLastEnd  time.Time
	noiseEMA    float64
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

// noteMic records level stats for a PCM16 LE mic frame and returns its peak.
func (v *voiceSession) noteMic(pcm []byte) int64 {
	v.micFrames.Add(1)
	v.micBytes.Add(int64(len(pcm)))
	var peak, sumSq int64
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
	return peak
}

// isSpeech classifies a mic frame. After gain, idle must NOT count as speech.
// Starts require absolute vadStartPeak only (no relative 3200 floor).
func (v *voiceSession) isSpeech(peak int64) bool {
	p := float64(peak)
	if !v.vadTalking {
		if v.noiseEMA < 1 {
			v.noiseEMA = p
		} else if p < vadStartPeak {
			// Only learn the floor from non-speech frames.
			v.noiseEMA = 0.96*v.noiseEMA + 0.04*p
		}
		return p >= vadStartPeak
	}
	return p >= vadHangPeak || p > v.noiseEMA*1.7
}

// armAwaitReply gates soft mic so noise cannot interrupt Gemini mid-think.
func (v *voiceSession) armAwaitReply(d time.Duration) {
	until := time.Now().Add(d).UnixNano()
	for {
		cur := v.awaitReplyUntil.Load()
		if cur >= until {
			return
		}
		if v.awaitReplyUntil.CompareAndSwap(cur, until) {
			return
		}
	}
}

func (v *voiceSession) clearAwaitReply() {
	v.awaitReplyUntil.Store(0)
}

// holdSoftMic drops idle/noise while awaiting a reply. Loud barge-in clears the gate.
func (v *voiceSession) holdSoftMic(peak int64, deviceID string) bool {
	until := v.awaitReplyUntil.Load()
	if until == 0 {
		return false
	}
	now := time.Now().UnixNano()
	if now >= until {
		// Still expecting audio: nudge Gemini once and keep noise out.
		if v.replyPending.Load() && v.awaitNudged.CompareAndSwap(false, true) && v.gs != nil {
			if err := v.gs.SendAudioStreamEnd(); err != nil {
				log.Printf("voice %s: re-EOS nudge: %v", deviceID, err)
			} else {
				log.Printf("voice %s: await timeout, reply pending — re-EOS, keep soft-gate", deviceID)
			}
			v.armAwaitReply(vadAwaitReply)
			return true
		}
		v.awaitReplyUntil.Store(0)
		log.Printf("voice %s: resume mic (await-reply timeout)", deviceID)
		return false
	}
	if float64(peak) >= vadBargePeak {
		v.awaitReplyUntil.Store(0)
		v.vadEnded = false
		v.awaitNudged.Store(false)
		log.Printf("voice %s: resume mic (barge-in peak=%d)", deviceID, peak)
		return false
	}
	return true
}

// noteSpeech drives hybrid VAD: after local silence, finalize the turn and gate soft mic.
func (v *voiceSession) noteSpeech(peak int64, deviceID string) {
	now := time.Now()
	// Right after Nemo speaks, speaker bleed looks loud — don't start a turn.
	if !v.vadTalking && now.UnixNano() < v.speakUntil.Load()+int64(vadPostPlay) {
		if peak < int64(vadStartPeak) {
			if v.noiseEMA < 1 {
				v.noiseEMA = float64(peak)
			} else {
				v.noiseEMA = 0.96*v.noiseEMA + 0.04*float64(peak)
			}
		}
		return
	}
	if v.isSpeech(peak) {
		v.lastLoud.Store(now.UnixNano())
		v.vadLastLoud = now
		v.replyPending.Store(true)
		if !v.vadTalking {
			v.vadTalking = true
			v.vadEnded = false
			v.vadSpeechAt = now
			log.Printf("voice %s: speech level (peak=%d noise=%.0f)", deviceID, peak, v.noiseEMA)
		}
		return
	}
	if !v.vadTalking || v.vadEnded || v.gs == nil {
		return
	}
	if now.Sub(v.vadSpeechAt) < vadMinSpeech || now.Sub(v.vadLastLoud) < vadEndSilence {
		return
	}
	if !v.vadLastEnd.IsZero() && now.Sub(v.vadLastEnd) < vadEndDebounce {
		return
	}
	v.vadEnded = true
	v.vadTalking = false
	v.vadEndedAt.Store(now.UnixNano())
	v.replyPending.Store(true)
	if err := v.gs.SendAudioStreamEnd(); err != nil {
		log.Printf("voice %s: audioStreamEnd: %v", deviceID, err)
		return
	}
	v.vadLastEnd = now
	v.awaitNudged.Store(false)
	v.armAwaitReply(vadAwaitReply)
	v.thinkAnnounced.Store(false)
	log.Printf("voice %s: end-of-speech (utterance %d ms) -> audioStreamEnd; soft-gate mic",
		deviceID, now.Sub(v.vadSpeechAt).Milliseconds())
}

func (v *voiceSession) resetVAD() {
	v.vadTalking = false
	v.vadEnded = false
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

type deviceConn struct {
	id   string
	conn *websocket.Conn
	wmu  sync.Mutex // gorilla allows one concurrent writer
	mu   sync.Mutex // guards vs
	vs   *voiceSession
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
	_ = d.conn.SetWriteDeadline(time.Now().Add(5 * time.Second))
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
	_ = d.writeJSON(map[string]string{"type": "auth_ok", "device_id": device.ID})

	h.mu.Lock()
	if old := h.online[device.ID]; old != nil {
		old.endVoice()
		_ = old.conn.Close()
	}
	h.online[device.ID] = d
	h.mu.Unlock()
	_ = h.store.TouchDevice(device.ID)
	log.Printf("device online: %s (%s)", device.Name, device.ID)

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
			h.forwardMic(d, data)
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
		case "session_end":
			d.endVoice()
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
			vs.speakUntil.Store(0)
			vs.clearAwaitReply()
			vs.resetVAD()
			_ = d.writeJSON(map[string]string{"type": "audio_flush"})
			_ = d.writeJSON(map[string]string{"type": "voice_state", "state": "listening"})
			if n > 0 || reason != "" {
				log.Printf("voice %s: flush playback (%s, dropped=%d)", d.id, reason, n)
			}
			return
		}
	}
}

// forwardMic relays robot PCM16 @16 kHz to Gemini (half-duplex while Nemo speaks).
func (h *Hub) forwardMic(d *deviceConn, pcm []byte) {
	vs := d.session()
	if vs == nil || vs.gs == nil {
		return
	}
	if vs.micMuted() {
		vs.micMuted_.Add(1)
		return
	}
	vs.noteArrival()
	peak := vs.noteMic(pcm)
	// After end-of-speech, drop soft/noise frames so Gemini is not interrupted mid-think.
	if vs.holdSoftMic(peak, d.id) {
		vs.micMuted_.Add(1)
		return
	}
	if err := vs.gs.SendAudio(pcm); err != nil {
		log.Printf("device %s mic->gemini: %v", d.id, err)
		return
	}
	vs.noteSpeech(peak, d.id)
}

func (h *Hub) startVoice(d *deviceConn) {
	d.endVoice()

	if h.gemini == nil || !h.gemini.Enabled() {
		_ = d.writeJSON(map[string]string{"type": "error", "message": "GEMINI_API_KEY not configured"})
		_ = d.writeJSON(map[string]string{"type": "session_end_ack"})
		return
	}

	ctx, cancel := context.WithTimeout(context.Background(), maxVoiceSession)
	vs := &voiceSession{ch: make(chan []byte, 512), cancel: cancel}

	handlers := gemini.SessionHandlers{
		OnTranscript: func(input bool, text string) {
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
			vs.speakAnnounced.Store(false)
			vs.thinkAnnounced.Store(false)
			_ = d.writeJSON(map[string]string{"type": "voice_state", "state": "settle"})
		},
		OnAudio: func(pcm []byte) {
			vs.outBytes.Add(int64(len(pcm)))
			vs.prevOK.Store(false) // mic gaps while Nemo speaks are not network issues
			vs.clearAwaitReply()
			vs.awaitNudged.Store(false)
			vs.resetVAD()
			vs.thinkAnnounced.Store(false)
			if vs.replyPending.CompareAndSwap(true, false) {
				if t := vs.vadEndedAt.Swap(0); t > 0 {
					log.Printf("voice %s: reply latency %d ms (end-of-speech -> first Nemo audio)",
						d.id, time.Since(time.Unix(0, t)).Milliseconds())
				} else if t := vs.lastLoud.Load(); t > 0 {
					log.Printf("voice %s: reply latency %d ms (last speech -> first Nemo audio)",
						d.id, time.Since(time.Unix(0, t)).Milliseconds())
				}
			}
			// Once per reply, before PCM — OLED anticipates before amp audio.
			if vs.speakAnnounced.CompareAndSwap(false, true) {
				_ = d.writeJSON(map[string]string{"type": "voice_state", "state": "speaking"})
			}
			vs.speakUntil.Store(time.Now().Add(echoTail).UnixNano())
			select {
			case vs.ch <- pcm:
			case <-ctx.Done():
			}
		},
		OnInterrupted: func() {
			// Empty interrupts (noise reopening a turn with nothing queued) were common;
			// still flush so OLED returns to listen, but log stays honest.
			h.flushPlayback(d, vs, "gemini-interrupt")
		},
		OnToolCall: func(name string, args map[string]any) map[string]any {
			log.Printf("voice %s: tool %s %v", d.id, name, args)
			return h.handleTool(d, name, args)
		},
		OnClose: func(err error) {
			// Only react if this is still the active session (not user-ended).
			d.mu.Lock()
			current := d.vs == vs
			if current {
				d.vs = nil
			}
			d.mu.Unlock()
			cancel()
			if !current {
				return
			}
			if err != nil {
				log.Printf("device %s gemini live closed: %v", d.id, err)
				_ = d.writeJSON(map[string]string{"type": "error", "message": "gemini: " + err.Error()})
			}
			_ = d.writeJSON(map[string]string{"type": "voice_state", "state": "idle"})
			_ = d.writeJSON(map[string]string{"type": "session_end_ack"})
		},
	}

	mem := h.store.GetMemory(d.id)
	gs, err := h.gemini.StartSession(ctx, d.id, handlers, mem)
	if err != nil {
		cancel()
		log.Printf("device %s start voice: %v", d.id, err)
		_ = d.writeJSON(map[string]string{"type": "error", "message": err.Error()})
		_ = d.writeJSON(map[string]string{"type": "session_end_ack"})
		return
	}
	vs.gs = gs

	d.mu.Lock()
	d.vs = vs
	d.mu.Unlock()

	go h.runPacer(ctx, d, vs)
	go vs.logStats(ctx, d.id)
	go func() {
		<-ctx.Done() // max duration or explicit end
		gs.Close()
	}()

	_ = d.writeJSON(map[string]string{"type": "session_start_ack"})
	_ = d.writeJSON(map[string]string{"type": "voice_state", "state": "listening"})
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
	if vs.gs != nil {
		vs.gs.Close()
	}
}

// runPacer sends model audio to the robot in 40 ms frames at ~real-time pace.
func (h *Hub) runPacer(ctx context.Context, d *deviceConn, vs *voiceSession) {
	var playEnd time.Time
	for {
		select {
		case <-ctx.Done():
			return
		case chunk := <-vs.ch:
			for len(chunk) > 0 {
				n := playFrameBytes
				if n > len(chunk) {
					n = len(chunk)
				}
				n &^= 1 // keep whole 16-bit samples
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
					select {
					case <-time.After(ahead - playLead):
					case <-ctx.Done():
						return
					}
				}
				playEnd = playEnd.Add(time.Duration(n/2) * time.Second / gemini.SpeakerSampleRate)
				vs.speakUntil.Store(playEnd.Add(echoTail).UnixNano())
				if err := d.writeBinary(part); err != nil {
					return
				}
				vs.sentFrames.Add(1)
			}
		}
	}
}

var validEmotions = map[string]bool{
	"happy": true, "sad": true, "surprised": true, "sleepy": true,
	"angry": true, "love": true, "suspicious": true, "dizzy": true,
}

var validModes = map[string]bool{"face": true, "clock": true, "weather": true}

func (h *Hub) handleTool(d *deviceConn, name string, args map[string]any) map[string]any {
	switch name {
	case "set_emotion":
		e, _ := args["emotion"].(string)
		e = strings.ToLower(strings.TrimSpace(e))
		if e == "confused" || e == "curious" {
			e = "suspicious"
		}
		if !validEmotions[e] {
			return map[string]any{"ok": false, "error": "invalid emotion"}
		}
		_ = d.writeJSON(map[string]string{"type": "set_emotion", "emotion": e})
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
	}
	return map[string]any{"ok": false, "error": "unknown tool " + name}
}

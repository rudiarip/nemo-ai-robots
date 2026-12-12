# 07 — Device pairing & voice

## Pairing

1. Deploy / jalankan backend + CMS
2. Login CMS → **Devices** → **Add device** (nama, mis. `desk-nemo-1`)
3. Salin `DEVICE_TOKEN`
4. Flash firmware, set NVS/`sdkconfig`:
   - Wi-Fi
   - `SERVER_URL=wss://your.domain/ws/device`
   - `DEVICE_TOKEN=...`
5. Reboot device → serial `auth_ok` → CMS status **online**

## Voice session (arsitektur)

1. **Tap lama** di device → `session_start` (OLED: telinga listening)
2. Backend membuka sesi **Gemini Live**, balas `session_start_ack` + `voice_state=listening`
3. Device stream PCM 16 kHz → Gemini; balasan 24 kHz di-pace ke speaker
4. OLED: `listening` (busur telinga) / `speaking` (gelombang + mulut)
5. Tool call:
   - `set_emotion` / `set_display_mode` / `get_weather`
   - `remember_fact` → simpan max 8 fakta per device (dipakai di sesi berikutnya)
6. **Stop**: tap singkat *atau* tap lama saat sesi aktif → `session_end`
   (atau otomatis setelah 10 menit)

Catatan perilaku:
- **Half-duplex**: mic dimute saat Nemo bicara (+echo tail). Tunggu selesai, baru
  bicara lagi — barge-in lokal dimatikan karena echo speaker sering memutus jawaban.
- OLED idle: pupil melirik sendiri, happy punya sparkle/blush; goyang/tap dari
  sleepy → bangun happy.
- Jika Gemini gagal, robot dapat `error` + `session_end_ack` (lihat log backend).

Cara tes:
1. Isi `GEMINI_API_KEY` (dan cek `GEMINI_MODEL`) di `.env` server, restart backend.
2. Robot online → tap lama → bicara; tap singkat untuk stop; coba potong jawaban Nemo.
3. Tes otomatis: `cd backend && go test ./...`

Kontrak framing: [01-architecture.md](01-architecture.md).

## Chat/Test di CMS

Sebelum hardware siap, gunakan **Chat/Test** untuk memverifikasi backend + (opsional) Gemini text path.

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

1. Tap lama di device → kirim `session_start`
2. Backend membuka sesi **Gemini Live** (`live_session.go`), membalas `session_start_ack`
3. Device stream binary PCM 16 kHz (20 ms/frame) → diteruskan ke Gemini
4. Audio balasan 24 kHz dikirim balik sebagai binary frame 40 ms, dipacing ~real-time
   (antrean firmware hanya 8 slot) → I2S amp
5. Tool call Gemini dijalankan backend:
   - `set_emotion` → JSON `set_emotion` ke OLED
   - `set_display_mode` → JSON `set_display_mode`
   - `get_weather` → hasil dikembalikan ke Gemini, lalu diucapkan
6. Tap lama lagi → `session_end`. Sesi otomatis berhenti setelah 10 menit.

Catatan perilaku:
- **Half-duplex**: mic dimute server saat Nemo bicara (+0,45 s) supaya suara speaker
  tidak terdengar sebagai suara pengguna. Tunggu Nemo selesai, baru bicara.
- Jika Gemini gagal (API key kosong / nama model salah), robot menerima `error` +
  `session_end_ack`; alasan lengkap ada di log backend (`start voice: ...`).

Cara tes:
1. Isi `GEMINI_API_KEY` (dan cek `GEMINI_MODEL`) di `.env` server, restart backend.
2. Robot online → tap lama → bicara, tunggu jawaban suara.
3. Tes otomatis tanpa hardware: `cd backend && go test ./...`

Kontrak framing: [01-architecture.md](01-architecture.md).

## Chat/Test di CMS

Sebelum hardware siap, gunakan **Chat/Test** untuk memverifikasi backend + (opsional) Gemini text path.

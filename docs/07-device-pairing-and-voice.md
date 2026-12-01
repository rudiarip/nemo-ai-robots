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

1. Touch / wake di device → kirim `session_start`
2. Device stream binary PCM 16 kHz ke `/ws/device`
3. Go proxy membuka / memakai sesi **Gemini Live**
4. Audio balasan 24 kHz binary kembali ke device → I2S amp
5. Tool call (`set_emotion`, `set_display_mode`, `get_weather`) dikirim sebagai JSON text frame

Scaffold tahap ini: WS auth + heartbeat + control JSON + stub Live connector.  
Duplex audio production dilengkapi di batch firmware berikutnya; kontrak framing sudah dikunci di [01-architecture.md](01-architecture.md).

## Chat/Test di CMS

Sebelum hardware siap, gunakan **Chat/Test** untuk memverifikasi backend + (opsional) Gemini text path.

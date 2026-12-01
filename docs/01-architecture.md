# 01 — Architecture

## Ringkasan

Nemo AI Robots memisahkan **device** (ESP32-S3) dan **cloud** (Go + Next.js di VPS).

- Device: OLED emosi/jam, mic, speaker, MPU6050, touch, Wi-Fi, WebSocket client
- Go backend: auth CMS, devices, weather (Open-Meteo), WebSocket device hub, proxy Gemini Live
- Persistence: file JSON ringan di volume `./data` (tanpa Postgres/Redis; mudah di-backup)
- Next.js CMS: pairing device, settings, chat/test (mobile-first)
- Gemini Live: percakapan suara low-latency (server-to-server; API key hanya di server)

**Out of scope tahap awal:** IR blaster / remote AC.

## Diagram

```mermaid
flowchart TB
  subgraph device [Robot_Device]
    Esp[ESP32_S3_Mini]
    Peripherals[OLED_Mic_Amp_MPU_Touch_Battery]
    Peripherals --> Esp
  end

  subgraph vps [VPS_Docker]
    Caddy[Caddy_TLS]
    Web[Nextjs_CMS]
    Api[Go_API_LiveProxy]
    Db[(Data_volume_JSON)]
    Caddy --> Web
    Caddy --> Api
    Api --> Db
    Web --> Api
  end

  Gemini[Gemini_Live_API]
  Weather[Open_Meteo]

  Esp <-->|WSS_/ws/device| Api
  Api <-->|WSS_BidiGenerateContent| Gemini
  Api --> Weather
```

## Audio & latency

| Arah | Format |
|------|--------|
| Mic → cloud | PCM 16-bit LE, 16 kHz mono, chunk 20–40 ms |
| Cloud → speaker | PCM 16-bit LE, 24 kHz mono (resample di device bila perlu) |

Pipeline primary: **Gemini Live** (satu sesi WSS bidirectional).  
Bukan primary: STT → LLM → TTS terpisah (lebih lambat).

## WebSocket framing (`/ws/device`)

Setelah connect, device kirim header auth:

```json
{ "type": "auth", "token": "<DEVICE_TOKEN>" }
```

### Text frames (JSON control)

| `type` | Arah | Arti |
|--------|------|------|
| `auth` | device → server | autentikasi |
| `auth_ok` / `auth_error` | server → device | hasil auth |
| `heartbeat` | device → server | keep-alive |
| `state` | device → server | emotion/display lokal |
| `set_emotion` | server → device | ganti wajah OLED |
| `set_display_mode` | server → device | `clock` / `weather` / `face` |
| `tool_result` | server → device | hasil tool (mis. cuaca) |
| `session_start` / `session_end` | bi-dir | sesi voice |
| `error` | server → device | pesan error |

### Binary frames

- Device → server: raw PCM mic (16 kHz)
- Server → device: raw PCM TTS/Live output (24 kHz)

Opcode/konvensi: **text = JSON control**, **binary = audio PCM**. Jangan campur metadata di binary tanpa header length tetap (MVP: pure PCM).

## Tool calls (Gemini → Go → device)

| Tool | Efek |
|------|------|
| `set_emotion` | OLED emotion |
| `set_display_mode` | mode tampilan |
| `get_weather` | fetch Open-Meteo, boleh dikembalikan ke model + OLED |

## Emotion states

`happy`, `sad`, `surprised`, `sleepy`, `angry`, `love`, `suspicious`, `dizzy`

Lokal override: shake MPU → `dizzy`; idle lama → `sleepy`; error jaringan → `sad` / `suspicious`.

## Keamanan

- `GEMINI_API_KEY` hanya di server (env Docker)
- Device memakai `DEVICE_TOKEN` (JWT/random) dari CMS
- CMS login: single `ADMIN_PASSWORD` + session cookie

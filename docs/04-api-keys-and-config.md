# 04 — API keys & config

## Env file

Salin root `.env.example` → `.env` (jangan di-commit).

| Variable | Wajib | Keterangan |
|----------|-------|------------|
| `GEMINI_API_KEY` | ya (voice) | dari [Google AI Studio](https://aistudio.google.com/apikey) |
| `GEMINI_MODEL` | tidak | model **Live** untuk suara, default `gemini-2.5-flash-native-audio-preview-09-2025` (cek nama model terbaru di docs Google; salah nama = sesi suara gagal dengan pesan `models/... not found`) |
| `ADMIN_PASSWORD` | ya | login CMS |
| `APP_URL` | ya | URL publik, mis. `https://nemo.example.com` |
| `DEVICE_JWT_SECRET` | ya | secret random panjang untuk token device |
| `WEATHER_LAT` | ya | latitude default |
| `WEATHER_LON` | ya | longitude default |
| `HTTP_ADDR` | tidak | default `:8080` (internal container) |
| `DATABASE_PATH` | tidak | default `/data/nemo.json` |
| `CORS_ORIGIN` | tidak | origin CMS, mis. `http://localhost:3000` |

## Yang tidak dipakai

- **AccuWeather** — cuaca memakai **Open-Meteo** (tanpa API key)
- Jangan taruh `GEMINI_API_KEY` di firmware

## Gemini Live

Backend membuka WSS ke Gemini Live (`BidiGenerateContent`) sebagai **server-to-server proxy**.

Jika model/endpoint berubah, update `GEMINI_MODEL` di `.env` lalu recreate container `api`:

```bash
docker compose up -d --build api
```

## Weather

`GET /api/weather` memanggil Open-Meteo dengan `WEATHER_LAT` / `WEATHER_LON` (atau query `?lat=&lon=`).

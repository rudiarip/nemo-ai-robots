# Nemo AI Robots

Desk companion robot berbasis **ESP32-S3 Mini** + **Gemini Live** (via Go proxy) + CMS **Next.js** mobile-first.

Tahap awal: jam, cuaca, emosi OLED, voice streaming architecture, touch, MPU — **tanpa IR/AC**.

Persistensi backend: file JSON ringan di volume `./data` (tanpa Postgres/Redis).

## Repo layout

```text
nemo-ai-robots/
  docs/        # arsitektur + tutorial E2E
  backend/     # Go API + Gemini Live proxy + SQLite
  web/         # Next.js CMS (mobile-first)
  firmware/    # ESP-IDF scaffold (flash ke ESP32-S3)
  docker-compose.yml
  Caddyfile
```

## Quick start (local)

1. Salin env: `cp .env.example .env` lalu isi `GEMINI_API_KEY`, `ADMIN_PASSWORD`, `DEVICE_JWT_SECRET`
2. Backend: `cd backend && go run ./cmd/server`
3. Web: `cd web && npm install && npm run dev`
4. Buka CMS: http://localhost:3000 (login pakai `ADMIN_PASSWORD`)

Atau semua via Docker: `docker compose up -d --build`

## Docs

Mulai dari [docs/01-architecture.md](docs/01-architecture.md), lalu ikuti urutan 02 → 07.

## License

Private / project scaffold.

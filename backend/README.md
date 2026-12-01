# Backend (Go)

Lightweight API + device WebSocket hub + Gemini Live scaffold.

```bash
cp ../.env.example ../.env
go run ./cmd/server
```

- Health: `GET /healthz`
- CMS auth cookie session
- Devices CRUD + `/ws/device`
- Weather: Open-Meteo
- Data file: `DATABASE_PATH` (default `./data/nemo.json`)

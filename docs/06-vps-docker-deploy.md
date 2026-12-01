# 06 — VPS Docker deploy (ringan)

Stack: **Caddy + Go API + Next standalone + data volume (JSON file)**. Tanpa Postgres/Redis.

## Prasyarat VPS

- Docker + Docker Compose plugin
- Domain mengarah ke IP VPS (A record) untuk HTTPS Caddy
- Port 80/443 terbuka

## Langkah

```bash
git clone git@github.com:rudiarip/nemo-ai-robots.git
cd nemo-ai-robots
cp .env.example .env
nano .env   # isi secret + APP_URL=https://your.domain
```

Edit `Caddyfile`: ganti `nemo.example.com` dengan domain Anda.

```bash
docker compose up -d --build
docker compose ps
curl -fsS https://your.domain/healthz
```

CMS: `https://your.domain/`  
API health (lewat Caddy): `/healthz` dan `/api/*`

## Volume & backup

Data hidup di `./data` (bind mount, default `nemo.json`). Backup berkala:

```bash
cp data/nemo.json data/nemo-$(date +%F).json
```

## Update

```bash
git pull
docker compose up -d --build
```

## Resource tip

Image multi-stage Alpine/standalone agar footprint kecil. Satu VPS 1 vCPU / 1 GB biasanya cukup untuk CMS pribadi + beberapa device.

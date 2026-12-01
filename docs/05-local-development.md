# 05 — Local development

## Prasyarat

- Go 1.22+
- Node.js 20+
- (Opsional) Docker Desktop

## 1. Env

```bash
cp .env.example .env
```

Isi minimal: `ADMIN_PASSWORD`, `DEVICE_JWT_SECRET`, `WEATHER_LAT`, `WEATHER_LON`.  
`GEMINI_API_KEY` dibutuhkan untuk sesi Live nyata; tanpa itu, REST/CMS tetap jalan.

## 2. Backend

```bash
cd backend
go mod tidy
go run ./cmd/server
```

Health: http://localhost:8080/healthz → `{"ok":true}`

## 3. Web CMS

```bash
cd web
npm install
npm run dev
```

Buka http://localhost:3000 — login dengan `ADMIN_PASSWORD`.

Pastikan `NEXT_PUBLIC_API_URL=http://localhost:8080` (lihat `web/.env.example`).

## 4. Tes cepat

1. Login CMS
2. Buat device → salin token
3. Halaman Chat/Test: kirim teks ke `/api/chat/test`
4. (Opsional) WS mock: connect ke `ws://localhost:8080/ws/device` lalu kirim JSON auth

## 5. Firmware terhadap PC lokal

Di firmware, `SERVER_URL=ws://<IP-LAN-PC>:8080/ws/device`  
HP/ESP dan PC harus satu jaringan; firewall Windows izinkan port 8080.

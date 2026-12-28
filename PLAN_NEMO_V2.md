# Rencana Pengembangan Nemo v2.0 (Wheeled AI Desk Robot)

Dokumen ini merangkum arsitektur final **Nemo v2.0** berbasis repo monorepo `E:\Python\nemo-ai-robots` tanpa merusak firmware **Nemo v1.0**.

## 1. Keputusan Utama yang Dikunci

| Komponen / Aspek | Keputusan Final |
| --- | --- |
| **Struktur Repo** | Subfolder baru `firmware-v2/` sejajar dengan `firmware/` (v1.0 tetap aman) |
| **Backend** | Tetap **1 Go backend** (`backend/`), multi-device via `device_type` & `capabilities` |
| **Layar** | **IPS TFT 1.3" ST7789 (7-pin SPI, 240×240 full color, tanpa CS, `BLK` → `3V3`)** |
| **Motor & Driver** | **DRV8833 (modul merah)** + **2× N20 gear motor (5V 100 RPM)** |
| **Sensor Gyro/IMU** | **MPU6050 di-takeout** pada Nemo v2.0 (`capabilities.imu = false`) |
| **Audio Rate** | **Global 16 kHz** (mic & speaker) — Go backend downsample output Gemini Live `24 kHz → 16 kHz` |
| **Trigger Obrolan** | Wake word **`"Halo Nemo"` / `"Hai Nemo"`** (VAD + ring buffer lokal) |
| **Akhir Obrolan** | **`"Dadah Nemo"` / `"Tidur Nemo"`** via tool `end_session` (*graceful close*) |
| **Sentuh (`TTP223`)** | Dipindah ke **`GPIO10`** (menghindari `GPIO1` *hardware pull-low*) |

---

## 2. Daftar Hardware Nemo v2.0

- **MCU:** ESP32-S3 SuperMini (semua pin memakai *outer edge header*, tanpa back pad, tanpa `GPIO1` & `GPIO3`)
- **Mikrofon:** INMP441 I2S Microphone
- **Amplifier & Speaker:** MAX98357 I2S 3W Class-D Amplifier + Speaker 3W 4Ω
- **Layar:** 1.3-inch IPS TFT LCD ST7789 (240×240, SPI 7-pin: `GND`, `VCC`, `SCL`, `SDA`, `RES`, `DC`, `BLK`)
- **Sentuh:** TTP223 Touch Sensor
- **Motor Driver:** DRV8833 dual H-bridge (modul merah: `AIN2`, `AIN1`, `STBY`, `BIN1`, `BIN2` / `AO1`, `AO2`, `BO2`, `BO1`)
- **Aktuator:** 2× N20 Gear Motors (5V, 100 RPM)
- **Daya:** Baterai 3.7V Li-ion 700–1000 mAh + Modul Charger Type-C dengan boost 5V + Saklar ON/OFF
- **Kapasitor (Wajib/Sangat Disarankan):**
  - Elco **`220 µF` atau `470 µF` `10V`/`16V` Low-ESR** di **`VM` – `GND`** pada DRV8833 (`+` ke `VM`, `-` ke `GND`)
  - Keramik **`100 nF` (kode `104`) ≥ 16V** paralel di **`VM` – `GND`** pada DRV8833
  - Opsional: 1× keramik **`100 nF` (`104`)** antar 2 terminal tiap motor N20 untuk redam noise sikat motor

---

## 3. Pinout Final ESP32-S3 SuperMini (13 Pin Edge Aman)

Mengaktifkan **USB Serial JTAG** (`CONFIG_ESP_CONSOLE_UART_DEFAULT=n`, `CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG=y`) sehingga `TX (GPIO43)` dan `RX (GPIO44)` bebas dipakai sebagai pin I/O digital.

| Perangkat | Pin Modul | Pin ESP32-S3 | Catatan |
| --- | --- | --- | --- |
| **DRV8833** | `AIN1` | `GPIO4` | PWM motor kiri maju/mundur |
| **DRV8833** | `AIN2` | `GPIO5` | PWM motor kiri maju/mundur |
| **DRV8833** | `BIN1` | `GPIO6` | PWM motor kanan maju/mundur |
| **DRV8833** | `BIN2` | `GPIO7` | PWM motor kanan maju/mundur |
| **DRV8833** | `STBY` | `3V3` | **Wajib ke `3V3`** agar driver aktif |
| **DRV8833** | `VM` / `GND` | `5V_SYS` / `GND` | Pasang elco 220–470 µF + keramik 100 nF |
| **I2S Shared Clock** | `SCK` (INMP441) + `BCLK` (MAX98357) | `GPIO8` | 1 port I2S full-duplex 16 kHz |
| **I2S Shared WS** | `WS` (INMP441) + `LRC` (MAX98357) | `GPIO9` | 1 port I2S full-duplex 16 kHz |
| **I2S Mic Data** | `SD` (INMP441) | `GPIO43` (`TX`) | Bebas karena log lewat USB |
| **I2S Amp Data** | `DIN` (MAX98357) | `GPIO44` (`RX`) | Bebas karena log lewat USB |
| **TTP223** | `I/O` | `GPIO10` | Menghindari `GPIO1` pull-low |
| **TFT ST7789** | `SDA` (MOSI) | `GPIO11` | SPI data |
| **TFT ST7789** | `SCL` (SCK) | `GPIO12` | SPI clock |
| **TFT ST7789** | `DC` | `GPIO13` | Data/Command |
| **TFT ST7789** | `RES` (RST) | `GPIO2` | Reset |
| **TFT ST7789** | `BLK` | `3V3` | Backlight selalu menyala (opsional MOSFET sleep) |

> **Catatan arah motor:** Urutan output PCB DRV8833 merah adalah `AO1`, `AO2`, `BO2`, `BO1`. Jika arah salah satu roda terbalik saat uji jalan, cukup ubah `MOTOR_INVERT_LEFT` / `MOTOR_INVERT_RIGHT` di `firmware-v2/main/pins_v2.h`.

---

## 4. Standar Audio Global 16 kHz

- **Mic uplink:** `16 kHz` PCM16 mono
- **Speaker downlink:** `16 kHz` PCM16 mono
- **Backend Go (`backend/internal/ws/hub.go`):**
  - Menerima audio mentah Gemini Live **`24 kHz`** (`gemini.SpeakerSampleRate`)
  - Melakukan downsample ringan **`24 kHz → 16 kHz`** (`downsample24kTo16k`)
  - Mengirim frame **`1280` bytes** (`40 ms @ 16 kHz PCM16 mono`)
- **Firmware v1.0 (`firmware/`):**
  - `NEMO_SPK_RATE_HZ` diubah dari `24000` → **`16000`**
  - `PLAY_SLOT_BYTES` di `audio_i2s.c` diubah dari `1920` → **`1280`**
  - **Wajib reflash Nemo v1.0** setelah backend diperbarui.

---

## 5. Lifelike Motion Engine (DRV8833)

Logic dasar mengadaptasi `TechTalkies/YouTube/95_Chatbot_on_wheels` dengan peningkatan:
- **PWM Ramping / Easing:** soft-start & soft-stop agar gerakan halus dan tidak membuat tegangan `5V_SYS` drop mendadak.
- **Micro-pause organik:** jeda kecil antar segmen gerakan agar terlihat hidup.
- **Virtual Desk Tether:** gerakan maju/mundur/belok dibuat simetris agar robot tidak kabur/jatuh dari meja.
- **Auto-Stop Safety:** motor otomatis `stop` saat `voice_state == "listening"` atau saat user tap 1× selama `ACTIVE`.

### Daftar 11 Gerakan Ekspresif + Gerakan Dasar
- **Dasar:** `stop`, `forward`, `backward`, `turn_left`, `turn_right`, `spin_left`, `spin_right`, `wiggle`
- **Ekspresif:** `greeting_roll`, `look_around`, `curious_peek`, `happy_dance`, `excited_hop`, `shy_retreat`, `surprised_jolt`, `shiver`, `sleepy_sway`, `nod_yes`, `shake_no`

### Pemetaan 14 Emosi Asli (`live_session.go`)

| Emosi | Gerakan Default |
| --- | --- |
| `happy` | `nod_yes` |
| `laugh` | `happy_dance` |
| `love` | `wiggle` |
| `wink` | `curious_peek` |
| `cool` | `greeting_roll` |
| `surprised` | `surprised_jolt` |
| `scared` | `shy_retreat` |
| `suspicious` | `look_around` |
| `angry` | `shake_no` |
| `sad` | `sleepy_sway` |
| `shy` | `shy_retreat` |
| `dizzy` | `spin_right` |
| `cold` | `shiver` |
| `bored` | `look_around` |

---

## 6. State Machine, Wake Word, & Gestur Sentuh

### A. State Machine
- **`ACTIVE`**: sesi Gemini Live terbuka, percakapan aktif, gerakan sinkron emosi & tool `move_robot`.
- **`IDLE_AWAKE`** *(15 detik – 3 menit tanpa aktivitas)*: melakukan gerakan acak berbobot ringan tiap 15–45 detik, tetap standby mendengar `"Halo Nemo"` / `"Hai Nemo"`.
- **`SLEEPING`** *(> 3 menit tanpa aktivitas)*: layar menampilkan animasi mata tertutup / `Zzz`, motor **`STOP` total**, mic `INMP441` tetap standby mendengar `"Halo Nemo"` / `"Hai Nemo"`.

### B. Wake Word & End Session
- **Mulai (`"Halo Nemo"` / `"Hai Nemo"`):** VAD + ring buffer lokal (~1.8–2 detik) di ESP32-S3 mengirim trigger/klip `wake_check` ke backend Go (catatan: versi lanjutan bisa mengganti deteksi lokal dengan *Edge Impulse / microWakeWord* sepenuhnya offline).
- **Akhiri (`"Dadah Nemo"` / `"Tidur Nemo"`):** Gemini Live memanggil tool `end_session` (`mode`: `"idle"` atau `"sleep"`). Backend menyalakan `pendingEndSession = true` sehingga kalimat perpisahan tidak terpotong; begitu playback selesai, backend mengirim `session_end_ack` (plus `mode`) dan menutup sesi Gemini Live.

### C. Skema Gestur Sentuh `TTP223` (`GPIO10`)

| Gestur | Saat `IDLE_AWAKE` | Saat `SLEEPING` | Saat `ACTIVE` (Ngobrol) |
| --- | --- | --- | --- |
| **Tap 1×** | Mata `love`/`wink` + `wiggle` lembut | Bangun (`surprised` → `happy` + `greeting_roll`) | Jika motor jalan → **`stop`** cepat; jika diam → `shy`/`love` |
| **Tap 2×** | Ganti mode layar (`face` → `clock` → `weather`) | Bangun + tampilkan jam/cuaca | Ganti mode layar tanpa memutus suara |
| **Tahan 4 detik** | Paksa masuk `SLEEPING` | — | Tutup sesi percakapan & masuk `SLEEPING` |

---

## 7. Perubahan Backend Go (`backend/`)

1. `internal/db/db.go`: tambah field opsional `device_type` dan `capabilities` (`imu`, `motors`, `display`, `speaker_hz`).
2. `internal/api/server.go`: `POST /api/devices` menerima `device_type` & `capabilities` opsional (default `v1`).
3. `internal/gemini/live_session.go`: tambah `SpeakerOutRate = 16000`, tool `move_robot`, tool `end_session`, dan update `liveSystemPrompt`.
4. `internal/ws/hub.go`:
   - `playFrameBytes = 1280` + `downsample24kTo16k`
   - Sinkronisasi emosi → perintah `{"type":"motor","action":...}` khusus device dengan `motors: true`
   - Auto-stop motor saat `voice_state == "listening"`
   - *Graceful close* untuk tool `end_session`
   - Handler dasar `wake_check`

---

## 8. Checklist Pengujian Bertahap

- [ ] Jalankan `go test ./...` di `backend/`
- [ ] Reflash Nemo v1.0 (`firmware/`) agar speaker sinkron di `16 kHz`
- [ ] Tes wiring `DRV8833` + kapasitor + arah roda N20 (kiri & kanan)
- [ ] Flash `firmware-v2/` ke ESP32-S3 SuperMini dan pairing sebagai device `v2` di dashboard web
- [ ] Verifikasi layar ST7789 240×240, mic INMP441, speaker MAX98357, sentuh `GPIO10`
- [ ] Uji wake word `"Halo Nemo"`, tool `move_robot`, emosi sinkron gerakan, dan `"Dadah Nemo"`

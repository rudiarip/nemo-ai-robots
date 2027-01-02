"use client";

import Link from "next/link";
import { useParams, useRouter } from "next/navigation";
import { useCallback, useEffect, useState } from "react";
import { api } from "@/lib/api";

type DeviceCapabilities = {
  imu: boolean;
  motors: boolean;
  display: string;
  speaker_hz: number;
};

type DeviceConfig = {
  vad_threshold_rms: number;
  sleep_timeout_sec: number;
  idle_min_sec: number;
  idle_max_sec: number;
  speaker_gain: number;
  motor_speed: number;
  display_rotation: number;
  boot_mode: string;
  wake_phrase: string;
  persona_prompt: string;
};

type Device = {
  id: string;
  name: string;
  token: string;
  online: boolean;
  last_seen?: string;
  device_type?: "v1" | "v2";
  capabilities?: DeviceCapabilities;
  config?: Partial<DeviceConfig>;
};

const EMOTIONS = [
  "happy",
  "sad",
  "surprised",
  "sleepy",
  "angry",
  "love",
  "suspicious",
  "dizzy",
  "laugh",
  "bored",
  "shy",
  "scared",
  "cool",
  "cold",
  "wink",
] as const;

const DEFAULT_CONFIG: DeviceConfig = {
  vad_threshold_rms: 1300,
  sleep_timeout_sec: 180,
  idle_min_sec: 45,
  idle_max_sec: 90,
  speaker_gain: 1.0,
  motor_speed: 180,
  display_rotation: 0,
  boot_mode: "face",
  wake_phrase: "Halo Nemo",
  persona_prompt: "",
};

function defaultCapsForType(dt: "v1" | "v2"): DeviceCapabilities {
  if (dt === "v2") {
    return { imu: false, motors: true, display: "tft_st7789", speaker_hz: 16000 };
  }
  return { imu: true, motors: false, display: "oled_ssd1306", speaker_hz: 16000 };
}

function effectiveCaps(d: Device): DeviceCapabilities {
  if (d.capabilities) return d.capabilities;
  return defaultCapsForType(d.device_type === "v2" ? "v2" : "v1");
}

function effectiveConfig(d: Device): DeviceConfig {
  return { ...DEFAULT_CONFIG, ...(d.config || {}) };
}

export default function DeviceDetailPage() {
  const router = useRouter();
  const params = useParams<{ id: string }>();
  const deviceId = params?.id || "";

  const [device, setDevice] = useState<Device | null>(null);
  const [notFound, setNotFound] = useState(false);
  const [emotion, setEmotion] = useState("happy");
  const [editType, setEditType] = useState<"v1" | "v2">("v2");
  const [editCaps, setEditCaps] = useState<DeviceCapabilities>(defaultCapsForType("v2"));
  const [editCfg, setEditCfg] = useState<DeviceConfig>(DEFAULT_CONFIG);
  const [initialized, setInitialized] = useState(false);
  const [busy, setBusy] = useState(false);
  const [error, setError] = useState("");
  const [notice, setNotice] = useState("");

  const load = useCallback(async () => {
    try {
      await api("/api/auth/me");
      const data = await api<{ devices: Device[] }>("/api/devices");
      const found = (data.devices || []).find((x) => x.id === deviceId) || null;
      if (!found) {
        setNotFound(true);
        setDevice(null);
      } else {
        setNotFound(false);
        setDevice(found);
        if (!initialized) {
          setEditType(found.device_type === "v2" ? "v2" : "v1");
          setEditCaps(effectiveCaps(found));
          setEditCfg(effectiveConfig(found));
          setInitialized(true);
        }
      }
      setError("");
    } catch {
      router.replace("/login");
    }
  }, [deviceId, initialized, router]);

  useEffect(() => {
    if (!deviceId) return;
    load();
    const t = setInterval(load, 6000);
    return () => clearInterval(t);
  }, [deviceId, load]);

  async function saveConfig() {
    if (!device) return;
    setBusy(true);
    setNotice("");
    setError("");
    try {
      await api(`/api/devices/${device.id}`, {
        method: "PATCH",
        body: JSON.stringify({
          device_type: editType,
          capabilities: editCaps,
          config: {
            vad_threshold_rms: Number(editCfg.vad_threshold_rms) || 1300,
            sleep_timeout_sec: Number(editCfg.sleep_timeout_sec) || 180,
            idle_min_sec: Number(editCfg.idle_min_sec) || 45,
            idle_max_sec: Number(editCfg.idle_max_sec) || 90,
            speaker_gain: Number(editCfg.speaker_gain) || 1.0,
            motor_speed: Number(editCfg.motor_speed) || 180,
            display_rotation: Number(editCfg.display_rotation) || 0,
            boot_mode: editCfg.boot_mode || "face",
            wake_phrase: editCfg.wake_phrase.trim() || "Halo Nemo",
            persona_prompt: editCfg.persona_prompt.trim(),
          },
        }),
      });
      setNotice("Pengaturan disimpan & dikirim live ke device yang online.");
      await load();
    } catch (err) {
      setError(err instanceof Error ? err.message : "Gagal menyimpan pengaturan");
    } finally {
      setBusy(false);
    }
  }

  async function removeDevice() {
    if (!device) return;
    if (!confirm(`Hapus device "${device.name}"?`)) return;
    try {
      await api(`/api/devices/${device.id}`, { method: "DELETE" });
      router.replace("/devices");
    } catch (err) {
      setError(err instanceof Error ? err.message : "Gagal menghapus device");
    }
  }

  async function sendEmotion(em: string) {
    if (!device) return;
    try {
      await api(`/api/devices/${device.id}/command`, {
        method: "POST",
        body: JSON.stringify({ type: "set_emotion", emotion: em }),
      });
    } catch (err) {
      setError(err instanceof Error ? err.message : "Device offline?");
    }
  }

  async function sendMotor(action: string) {
    if (!device) return;
    try {
      await api(`/api/devices/${device.id}/command`, {
        method: "POST",
        body: JSON.stringify({ type: "motor", action }),
      });
    } catch (err) {
      setError(err instanceof Error ? err.message : "Device offline?");
    }
  }

  async function sendMode(mode: "face" | "clock" | "weather") {
    if (!device) return;
    try {
      await api(`/api/devices/${device.id}/command`, {
        method: "POST",
        body: JSON.stringify({ type: "set_display_mode", mode }),
      });
    } catch (err) {
      setError(err instanceof Error ? err.message : "Device offline?");
    }
  }

  if (notFound) {
    return (
      <main>
        <p className="muted">
          <Link href="/devices">← Kembali ke Devices</Link>
        </p>
        <div className="card" style={{ marginTop: 12 }}>
          Device tidak ditemukan.
        </div>
      </main>
    );
  }

  if (!device) {
    return (
      <main>
        <p className="muted">Memuat detail device…</p>
      </main>
    );
  }

  const c = effectiveCaps(device);
  const dt = device.device_type === "v2" ? "v2" : "v1";

  return (
    <main>
      <p className="muted" style={{ marginBottom: 8 }}>
        <Link href="/devices">← Kembali ke Devices</Link>
      </p>

      <div className="card">
        <div className="row">
          <h1 style={{ margin: 0 }}>{device.name}</h1>
          <span className={`badge ${device.online ? "online" : "offline"}`}>
            {device.online ? "online" : "offline"}
          </span>
        </div>
        <div
          className="row"
          style={{ marginTop: 8, gap: 6, flexWrap: "wrap", justifyContent: "flex-start" }}
        >
          <span className="badge">{dt.toUpperCase()}</span>
          <span className="badge">
            {c.display === "tft_st7789" ? "TFT ST7789" : "OLED SSD1306"}
          </span>
          {c.motors ? <span className="badge online">Motor ({editCfg.motor_speed})</span> : null}
          {c.imu ? <span className="badge online">IMU</span> : null}
          <span className="badge">Rotasi {editCfg.display_rotation}°</span>
          <span className="badge">Gain {editCfg.speaker_gain}×</span>
        </div>
        <p className="muted" style={{ marginTop: 10 }}>
          ID: {device.id}
        </p>
        <p className="mono">token: {device.token}</p>
      </div>

      {error ? <p className="error">{error}</p> : null}
      {notice ? <p className="muted" style={{ marginBottom: 12 }}>{notice}</p> : null}

      <div className="card stack">
        <div className="row" style={{ justifyContent: "space-between", alignItems: "center", flexWrap: "wrap", gap: 8 }}>
          <strong>Kontrol & Mode Layar</strong>
          <div className="row" style={{ gap: 6 }}>
            <button type="button" className="secondary" onClick={() => sendMode("face")} disabled={!device.online}>
              Face
            </button>
            <button type="button" className="secondary" onClick={() => sendMode("clock")} disabled={!device.online}>
              Clock
            </button>
            <button type="button" className="secondary" onClick={() => sendMode("weather")} disabled={!device.online}>
              Weather
            </button>
          </div>
        </div>

        <div className="row" style={{ gap: 8, flexWrap: "wrap", justifyContent: "flex-start" }}>
          <select
            value={emotion}
            onChange={(e) => setEmotion(e.target.value)}
            disabled={!device.online}
            aria-label="Pilih emotion"
          >
            {EMOTIONS.map((em) => (
              <option key={em} value={em}>
                {em}
              </option>
            ))}
          </select>
          <button
            type="button"
            className="secondary"
            onClick={() => sendEmotion(emotion)}
            disabled={!device.online}
          >
            Set emotion
          </button>
        </div>

        {c.motors ? (
          <div style={{ marginTop: 6 }}>
            <div className="muted" style={{ fontSize: 13, marginBottom: 8 }}>
              D-pad Motor
            </div>
            <div
              style={{
                display: "grid",
                gridTemplateColumns: "repeat(3, minmax(0, 1fr))",
                gap: 6,
                maxWidth: 280,
              }}
            >
              <button type="button" className="secondary" onClick={() => sendMotor("wiggle")} disabled={!device.online}>
                Wiggle
              </button>
              <button type="button" onClick={() => sendMotor("forward")} disabled={!device.online}>
                ▲ Maju
              </button>
              <button type="button" className="secondary" onClick={() => sendMotor("happy_dance")} disabled={!device.online}>
                Joget
              </button>
              <button type="button" onClick={() => sendMotor("turn_left")} disabled={!device.online}>
                ◀ Kiri
              </button>
              <button type="button" className="danger" onClick={() => sendMotor("stop")} disabled={!device.online}>
                ■ Stop
              </button>
              <button type="button" onClick={() => sendMotor("turn_right")} disabled={!device.online}>
                Kanan ▶
              </button>
              <span />
              <button type="button" onClick={() => sendMotor("backward")} disabled={!device.online}>
                ▼ Mundur
              </button>
              <span />
            </div>
          </div>
        ) : null}
      </div>

      <div className="card stack">
        <strong>Konfigurasi Device</strong>

        <div className="muted" style={{ fontSize: 13 }}>Hardware</div>
        <div className="row" style={{ gap: 8, flexWrap: "wrap", justifyContent: "flex-start" }}>
          <label className="muted" style={{ fontSize: 13 }}>
            Tipe:{" "}
            <select
              value={editType}
              onChange={(e) => {
                const next = e.target.value === "v1" ? "v1" : "v2";
                setEditType(next);
                setEditCaps(defaultCapsForType(next));
              }}
            >
              <option value="v2">v2</option>
              <option value="v1">v1</option>
            </select>
          </label>
          <label className="muted" style={{ fontSize: 13 }}>
            Layar:{" "}
            <select
              value={editCaps.display}
              onChange={(e) => setEditCaps((prev) => ({ ...prev, display: e.target.value }))}
            >
              <option value="tft_st7789">TFT ST7789</option>
              <option value="oled_ssd1306">OLED SSD1306</option>
            </select>
          </label>
        </div>
        <div className="row" style={{ gap: 16, flexWrap: "wrap", fontSize: 13, justifyContent: "flex-start" }}>
          <label style={{ display: "flex", alignItems: "center", gap: 6 }}>
            <input
              type="checkbox"
              checked={editCaps.motors}
              onChange={(e) => setEditCaps((prev) => ({ ...prev, motors: e.target.checked }))}
            />
            Motor / Roda
          </label>
          <label style={{ display: "flex", alignItems: "center", gap: 6 }}>
            <input
              type="checkbox"
              checked={editCaps.imu}
              onChange={(e) => setEditCaps((prev) => ({ ...prev, imu: e.target.checked }))}
            />
            IMU / Sensor gerak
          </label>
        </div>

        <div className="muted" style={{ fontSize: 13, marginTop: 6 }}>Perilaku & Audio</div>
        <div className="row" style={{ gap: 8, flexWrap: "wrap", justifyContent: "flex-start" }}>
          <label className="muted" style={{ fontSize: 13 }}>
            VAD Mic (RMS):{" "}
            <input
              type="number"
              min={300}
              max={8000}
              step={50}
              style={{ width: 90 }}
              value={editCfg.vad_threshold_rms}
              onChange={(e) => setEditCfg((p) => ({ ...p, vad_threshold_rms: Number(e.target.value) }))}
            />
          </label>
          <label className="muted" style={{ fontSize: 13 }}>
            Tidur otomatis (dtk):{" "}
            <input
              type="number"
              min={30}
              max={3600}
              step={10}
              style={{ width: 85 }}
              value={editCfg.sleep_timeout_sec}
              onChange={(e) => setEditCfg((p) => ({ ...p, sleep_timeout_sec: Number(e.target.value) }))}
            />
          </label>
          <label className="muted" style={{ fontSize: 13 }}>
            Gain speaker:{" "}
            <input
              type="number"
              min={0.2}
              max={2.0}
              step={0.1}
              style={{ width: 72 }}
              value={editCfg.speaker_gain}
              onChange={(e) => setEditCfg((p) => ({ ...p, speaker_gain: Number(e.target.value) }))}
            />
          </label>
        </div>
        <div className="row" style={{ gap: 8, flexWrap: "wrap", justifyContent: "flex-start" }}>
          <label className="muted" style={{ fontSize: 13 }}>
            Mode gabut min (dtk):{" "}
            <input
              type="number"
              min={10}
              max={600}
              style={{ width: 72 }}
              value={editCfg.idle_min_sec}
              onChange={(e) => setEditCfg((p) => ({ ...p, idle_min_sec: Number(e.target.value) }))}
            />
          </label>
          <label className="muted" style={{ fontSize: 13 }}>
            max (dtk):{" "}
            <input
              type="number"
              min={15}
              max={900}
              style={{ width: 72 }}
              value={editCfg.idle_max_sec}
              onChange={(e) => setEditCfg((p) => ({ ...p, idle_max_sec: Number(e.target.value) }))}
            />
          </label>
        </div>

        <div className="muted" style={{ fontSize: 13, marginTop: 6 }}>Motor & Tampilan</div>
        <div className="row" style={{ gap: 8, flexWrap: "wrap", justifyContent: "flex-start" }}>
          <label className="muted" style={{ fontSize: 13 }}>
            Speed motor (60–255):{" "}
            <input
              type="number"
              min={60}
              max={255}
              style={{ width: 76 }}
              value={editCfg.motor_speed}
              onChange={(e) => setEditCfg((p) => ({ ...p, motor_speed: Number(e.target.value) }))}
            />
          </label>
          <label className="muted" style={{ fontSize: 13 }}>
            Rotasi layar:{" "}
            <select
              value={editCfg.display_rotation}
              onChange={(e) => setEditCfg((p) => ({ ...p, display_rotation: Number(e.target.value) }))}
            >
              <option value={0}>0°</option>
              <option value={90}>90°</option>
              <option value={180}>180°</option>
              <option value={270}>270°</option>
            </select>
          </label>
          <label className="muted" style={{ fontSize: 13 }}>
            Mode boot:{" "}
            <select
              value={editCfg.boot_mode}
              onChange={(e) => setEditCfg((p) => ({ ...p, boot_mode: e.target.value }))}
            >
              <option value="face">face</option>
              <option value="clock">clock</option>
              <option value="weather">weather</option>
            </select>
          </label>
        </div>

        <div className="muted" style={{ fontSize: 13, marginTop: 6 }}>Karakter</div>
        <label className="muted" style={{ fontSize: 13 }}>
          Wake phrase / nama panggilan:
          <input
            value={editCfg.wake_phrase}
            placeholder="Halo Nemo"
            onChange={(e) => setEditCfg((p) => ({ ...p, wake_phrase: e.target.value }))}
          />
        </label>
        <label className="muted" style={{ fontSize: 13 }}>
          System prompt kepribadian tambahan (opsional):
          <textarea
            rows={3}
            placeholder="Mis. Bicara ceria dan ramah anak, sering pakai analogi luar angkasa."
            value={editCfg.persona_prompt}
            onChange={(e) => setEditCfg((p) => ({ ...p, persona_prompt: e.target.value }))}
          />
        </label>

        <div className="row" style={{ gap: 8, justifyContent: "space-between", flexWrap: "wrap" }}>
          <button type="button" onClick={saveConfig} disabled={busy}>
            Simpan pengaturan
          </button>
          <button type="button" className="danger" onClick={removeDevice}>
            Hapus device
          </button>
        </div>
      </div>
    </main>
  );
}

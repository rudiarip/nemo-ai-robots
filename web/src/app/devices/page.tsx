"use client";

import { FormEvent, useCallback, useEffect, useState } from "react";
import { useRouter } from "next/navigation";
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
  return {
    ...DEFAULT_CONFIG,
    ...(d.config || {}),
  };
}

export default function DevicesPage() {
  const router = useRouter();
  const [devices, setDevices] = useState<Device[]>([]);
  const [name, setName] = useState("");
  const [deviceType, setDeviceType] = useState<"v1" | "v2">("v2");
  const [caps, setCaps] = useState<DeviceCapabilities>(defaultCapsForType("v2"));
  const [error, setError] = useState("");
  const [notice, setNotice] = useState("");
  const [busy, setBusy] = useState(false);
  const [emotionById, setEmotionById] = useState<Record<string, string>>({});
  const [editingId, setEditingId] = useState<string | null>(null);
  const [editType, setEditType] = useState<"v1" | "v2">("v2");
  const [editCaps, setEditCaps] = useState<DeviceCapabilities>(defaultCapsForType("v2"));
  const [editCfg, setEditCfg] = useState<DeviceConfig>(DEFAULT_CONFIG);

  const load = useCallback(async () => {
    try {
      await api("/api/auth/me");
      const data = await api<{ devices: Device[] }>("/api/devices");
      setDevices(data.devices || []);
      setError("");
    } catch {
      router.replace("/login");
    }
  }, [router]);

  useEffect(() => {
    load();
    const t = setInterval(load, 8000);
    return () => clearInterval(t);
  }, [load]);

  function onNewTypeChange(next: "v1" | "v2") {
    setDeviceType(next);
    setCaps(defaultCapsForType(next));
  }

  async function createDevice(e: FormEvent) {
    e.preventDefault();
    setBusy(true);
    setNotice("");
    try {
      await api("/api/devices", {
        method: "POST",
        body: JSON.stringify({
          name,
          device_type: deviceType,
          capabilities: caps,
        }),
      });
      setName("");
      await load();
    } catch (err) {
      setError(err instanceof Error ? err.message : "Gagal menambah device");
    } finally {
      setBusy(false);
    }
  }

  function startEdit(d: Device) {
    const dt = d.device_type === "v2" ? "v2" : "v1";
    setEditingId(d.id);
    setEditType(dt);
    setEditCaps(effectiveCaps(d));
    setEditCfg(effectiveConfig(d));
    setNotice("");
  }

  async function saveEdit(id: string) {
    setBusy(true);
    setNotice("");
    try {
      await api(`/api/devices/${id}`, {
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
      setEditingId(null);
      setNotice("Pengaturan disimpan & dikirim live ke device yang online.");
      await load();
    } catch (err) {
      setError(err instanceof Error ? err.message : "Gagal menyimpan pengaturan device");
    } finally {
      setBusy(false);
    }
  }

  async function removeDevice(id: string) {
    if (!confirm("Hapus device ini?")) return;
    await api(`/api/devices/${id}`, { method: "DELETE" });
    await load();
  }

  async function sendEmotion(id: string, emotion: string) {
    try {
      await api(`/api/devices/${id}/command`, {
        method: "POST",
        body: JSON.stringify({ type: "set_emotion", emotion }),
      });
    } catch (err) {
      setError(err instanceof Error ? err.message : "Device offline?");
    }
  }

  async function sendMotor(id: string, action: string) {
    try {
      await api(`/api/devices/${id}/command`, {
        method: "POST",
        body: JSON.stringify({ type: "motor", action }),
      });
    } catch (err) {
      setError(err instanceof Error ? err.message : "Device offline?");
    }
  }

  async function sendMode(id: string, mode: "face" | "clock" | "weather") {
    try {
      await api(`/api/devices/${id}/command`, {
        method: "POST",
        body: JSON.stringify({ type: "set_display_mode", mode }),
      });
    } catch (err) {
      setError(err instanceof Error ? err.message : "Device offline?");
    }
  }

  return (
    <main>
      <h1>Devices</h1>
      <p className="sub">Pair ESP32, atur fitur hardware, audio, motor, layar, dan karakter Nemo.</p>

      <form className="card stack" onSubmit={createDevice}>
        <input
          placeholder="Nama device (mis. desk-nemo-2)"
          value={name}
          onChange={(e) => setName(e.target.value)}
          required
        />
        <div className="row" style={{ gap: 8, flexWrap: "wrap" }}>
          <label className="muted" style={{ fontSize: 13 }}>
            Tipe:{" "}
            <select
              value={deviceType}
              onChange={(e) => onNewTypeChange(e.target.value === "v1" ? "v1" : "v2")}
            >
              <option value="v2">v2 (Beroda / TFT)</option>
              <option value="v1">v1 (Meja / OLED)</option>
            </select>
          </label>
          <label className="muted" style={{ fontSize: 13 }}>
            Layar:{" "}
            <select
              value={caps.display}
              onChange={(e) => setCaps((c) => ({ ...c, display: e.target.value }))}
            >
              <option value="tft_st7789">TFT ST7789</option>
              <option value="oled_ssd1306">OLED SSD1306</option>
            </select>
          </label>
        </div>
        <div className="row" style={{ gap: 16, flexWrap: "wrap", fontSize: 13 }}>
          <label style={{ display: "flex", alignItems: "center", gap: 6 }}>
            <input
              type="checkbox"
              checked={caps.motors}
              onChange={(e) => setCaps((c) => ({ ...c, motors: e.target.checked }))}
            />
            Motor / Roda
          </label>
          <label style={{ display: "flex", alignItems: "center", gap: 6 }}>
            <input
              type="checkbox"
              checked={caps.imu}
              onChange={(e) => setCaps((c) => ({ ...c, imu: e.target.checked }))}
            />
            IMU / Sensor gerak
          </label>
        </div>
        <button type="submit" disabled={busy}>
          Tambah device
        </button>
      </form>

      {error ? <p className="error">{error}</p> : null}
      {notice ? <p className="muted" style={{ marginBottom: 12 }}>{notice}</p> : null}

      {devices.length === 0 ? (
        <div className="card muted">Belum ada device.</div>
      ) : (
        devices.map((d) => {
          const dt = d.device_type === "v2" ? "v2" : "v1";
          const c = effectiveCaps(d);
          const cfg = effectiveConfig(d);
          const isEditing = editingId === d.id;
          return (
            <div className="card" key={d.id}>
              <div className="row">
                <strong>{d.name}</strong>
                <span className={`badge ${d.online ? "online" : "offline"}`}>
                  {d.online ? "online" : "offline"}
                </span>
              </div>
              <div className="row" style={{ marginTop: 8, gap: 6, flexWrap: "wrap", justifyContent: "flex-start" }}>
                <span className="badge">{dt.toUpperCase()}</span>
                <span className="badge">{c.display === "tft_st7789" ? "TFT ST7789" : "OLED SSD1306"}</span>
                {c.motors ? <span className="badge online">Motor ({cfg.motor_speed})</span> : null}
                {c.imu ? <span className="badge online">IMU</span> : null}
                <span className="badge">Rotasi {cfg.display_rotation}°</span>
                <span className="badge">Gain {cfg.speaker_gain}×</span>
              </div>
              <p className="muted" style={{ marginTop: 8 }}>
                ID: {d.id} · Wake: &ldquo;{cfg.wake_phrase}&rdquo; · Boot: {cfg.boot_mode}
              </p>
              <p className="mono">token: {d.token}</p>

              {isEditing ? (
                <div className="stack" style={{ marginTop: 12, paddingTop: 12, borderTop: "1px solid rgba(255,255,255,0.1)" }}>
                  <strong style={{ fontSize: 13 }}>Hardware</strong>
                  <div className="row" style={{ gap: 8, flexWrap: "wrap" }}>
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
                  <div className="row" style={{ gap: 16, flexWrap: "wrap", fontSize: 13 }}>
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

                  <strong style={{ fontSize: 13, marginTop: 6 }}>Perilaku & Audio</strong>
                  <div className="row" style={{ gap: 8, flexWrap: "wrap" }}>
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
                  <div className="row" style={{ gap: 8, flexWrap: "wrap" }}>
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

                  <strong style={{ fontSize: 13, marginTop: 6 }}>Motor & Tampilan</strong>
                  <div className="row" style={{ gap: 8, flexWrap: "wrap" }}>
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

                  <strong style={{ fontSize: 13, marginTop: 6 }}>Karakter</strong>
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

                  <div className="row" style={{ gap: 8, justifyContent: "flex-start" }}>
                    <button type="button" onClick={() => saveEdit(d.id)} disabled={busy}>
                      Simpan pengaturan
                    </button>
                    <button type="button" className="secondary" onClick={() => setEditingId(null)}>
                      Batal
                    </button>
                  </div>
                </div>
              ) : null}

              {c.motors ? (
                <div
                  className="stack"
                  style={{ marginTop: 12, paddingTop: 12, borderTop: "1px solid rgba(255,255,255,0.08)", gap: 8 }}
                >
                  <div className="row" style={{ justifyContent: "space-between", alignItems: "center" }}>
                    <strong style={{ fontSize: 13 }}>Kontrol Motor</strong>
                    <div className="row" style={{ gap: 6 }}>
                      <button
                        type="button"
                        className="secondary"
                        style={{ padding: "4px 10px", fontSize: 12 }}
                        onClick={() => sendMode(d.id, "face")}
                        disabled={!d.online}
                      >
                        Face
                      </button>
                      <button
                        type="button"
                        className="secondary"
                        style={{ padding: "4px 10px", fontSize: 12 }}
                        onClick={() => sendMode(d.id, "clock")}
                        disabled={!d.online}
                      >
                        Clock
                      </button>
                      <button
                        type="button"
                        className="secondary"
                        style={{ padding: "4px 10px", fontSize: 12 }}
                        onClick={() => sendMode(d.id, "weather")}
                        disabled={!d.online}
                      >
                        Weather
                      </button>
                    </div>
                  </div>
                  <div
                    style={{
                      display: "grid",
                      gridTemplateColumns: "repeat(3, minmax(0, 1fr))",
                      gap: 6,
                      maxWidth: 260,
                    }}
                  >
                    <button
                      type="button"
                      className="secondary"
                      onClick={() => sendMotor(d.id, "wiggle")}
                      disabled={!d.online}
                      title="Wiggle"
                    >
                      Wiggle
                    </button>
                    <button
                      type="button"
                      onClick={() => sendMotor(d.id, "forward")}
                      disabled={!d.online}
                      title="Maju"
                    >
                      ▲ Maju
                    </button>
                    <button
                      type="button"
                      className="secondary"
                      onClick={() => sendMotor(d.id, "happy_dance")}
                      disabled={!d.online}
                      title="Joget"
                    >
                      Joget
                    </button>
                    <button
                      type="button"
                      onClick={() => sendMotor(d.id, "turn_left")}
                      disabled={!d.online}
                      title="Kiri"
                    >
                      ◀ Kiri
                    </button>
                    <button
                      type="button"
                      className="danger"
                      onClick={() => sendMotor(d.id, "stop")}
                      disabled={!d.online}
                      title="Stop"
                    >
                      ■ Stop
                    </button>
                    <button
                      type="button"
                      onClick={() => sendMotor(d.id, "turn_right")}
                      disabled={!d.online}
                      title="Kanan"
                    >
                      Kanan ▶
                    </button>
                    <span />
                    <button
                      type="button"
                      onClick={() => sendMotor(d.id, "backward")}
                      disabled={!d.online}
                      title="Mundur"
                    >
                      ▼ Mundur
                    </button>
                    <span />
                  </div>
                </div>
              ) : null}

              <div className="row" style={{ marginTop: 12, gap: 8, flexWrap: "wrap" }}>
                <select
                  value={emotionById[d.id] || "happy"}
                  onChange={(e) => setEmotionById((m) => ({ ...m, [d.id]: e.target.value }))}
                  disabled={!d.online}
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
                  onClick={() => sendEmotion(d.id, emotionById[d.id] || "happy")}
                  disabled={!d.online}
                >
                  Set emotion
                </button>
                <button type="button" className="secondary" onClick={() => startEdit(d)}>
                  Edit config
                </button>
                <button type="button" className="danger" onClick={() => removeDevice(d.id)}>
                  Hapus
                </button>
              </div>
            </div>
          );
        })
      )}
    </main>
  );
}

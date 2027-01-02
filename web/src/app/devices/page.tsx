"use client";

import Link from "next/link";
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

export default function DevicesPage() {
  const router = useRouter();
  const [devices, setDevices] = useState<Device[]>([]);
  const [name, setName] = useState("");
  const [deviceType, setDeviceType] = useState<"v1" | "v2">("v2");
  const [caps, setCaps] = useState<DeviceCapabilities>(defaultCapsForType("v2"));
  const [error, setError] = useState("");
  const [busy, setBusy] = useState(false);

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
    try {
      const created = await api<Device>("/api/devices", {
        method: "POST",
        body: JSON.stringify({
          name,
          device_type: deviceType,
          capabilities: caps,
        }),
      });
      setName("");
      if (created?.id) {
        router.push(`/devices/${created.id}`);
        return;
      }
      await load();
    } catch (err) {
      setError(err instanceof Error ? err.message : "Gagal menambah device");
    } finally {
      setBusy(false);
    }
  }

  return (
    <main>
      <h1>Devices</h1>
      <p className="sub">Daftar robot Nemo. Klik device untuk kontrol motor, emosi, dan konfigurasi.</p>

      <form className="card stack" onSubmit={createDevice}>
        <input
          placeholder="Nama device baru (mis. desk-nemo-2)"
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

      {devices.length === 0 ? (
        <div className="card muted">Belum ada device.</div>
      ) : (
        devices.map((d) => {
          const dt = d.device_type === "v2" ? "v2" : "v1";
          const c = effectiveCaps(d);
          return (
            <div className="card" key={d.id}>
              <div className="row">
                <strong>{d.name}</strong>
                <span className={`badge ${d.online ? "online" : "offline"}`}>
                  {d.online ? "online" : "offline"}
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
                {c.motors ? <span className="badge online">Motor</span> : null}
                {c.imu ? <span className="badge online">IMU</span> : null}
              </div>
              <div
                className="row"
                style={{ marginTop: 12, justifyContent: "space-between", alignItems: "center", gap: 8 }}
              >
                <span className="muted" style={{ fontSize: 12 }}>
                  ID: {d.id.slice(0, 8)}…
                </span>
                <Link href={`/devices/${d.id}`}>
                  <button type="button" className="secondary">
                    Detail & Kontrol →
                  </button>
                </Link>
              </div>
            </div>
          );
        })
      )}
    </main>
  );
}

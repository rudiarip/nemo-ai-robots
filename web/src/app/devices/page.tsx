"use client";

import { FormEvent, useCallback, useEffect, useState } from "react";
import { useRouter } from "next/navigation";
import { api } from "@/lib/api";

type Device = {
  id: string;
  name: string;
  token: string;
  online: boolean;
  last_seen?: string;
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

export default function DevicesPage() {
  const router = useRouter();
  const [devices, setDevices] = useState<Device[]>([]);
  const [name, setName] = useState("");
  const [error, setError] = useState("");
  const [busy, setBusy] = useState(false);
  const [emotionById, setEmotionById] = useState<Record<string, string>>({});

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

  async function createDevice(e: FormEvent) {
    e.preventDefault();
    setBusy(true);
    try {
      await api("/api/devices", { method: "POST", body: JSON.stringify({ name }) });
      setName("");
      await load();
    } catch (err) {
      setError(err instanceof Error ? err.message : "Gagal menambah device");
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

  return (
    <main>
      <h1>Devices</h1>
      <p className="sub">Pair ESP32 dengan token, pantau online status.</p>

      <form className="card stack" onSubmit={createDevice}>
        <input
          placeholder="Nama device (mis. desk-nemo-1)"
          value={name}
          onChange={(e) => setName(e.target.value)}
          required
        />
        <button type="submit" disabled={busy}>
          Tambah device
        </button>
      </form>

      {error ? <p className="error">{error}</p> : null}

      {devices.length === 0 ? (
        <div className="card muted">Belum ada device.</div>
      ) : (
        devices.map((d) => (
          <div className="card" key={d.id}>
            <div className="row">
              <strong>{d.name}</strong>
              <span className={`badge ${d.online ? "online" : "offline"}`}>
                {d.online ? "online" : "offline"}
              </span>
            </div>
            <p className="muted" style={{ marginTop: 8 }}>
              ID: {d.id}
            </p>
            <p className="mono">token: {d.token}</p>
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
              <button type="button" className="danger" onClick={() => removeDevice(d.id)}>
                Hapus
              </button>
            </div>
          </div>
        ))
      )}
    </main>
  );
}

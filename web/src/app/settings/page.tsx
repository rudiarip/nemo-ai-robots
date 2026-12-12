"use client";

import { FormEvent, useEffect, useState } from "react";
import { useRouter } from "next/navigation";
import { api } from "@/lib/api";

type Settings = {
  timezone: string;
  default_emotion: string;
  weather_lat: string;
  weather_lon: string;
  gemini_configured: boolean;
  gemini_model: string;
  app_url: string;
};

const emotions = ["happy", "sad", "surprised", "sleepy", "angry", "love", "suspicious", "dizzy"];

export default function SettingsPage() {
  const router = useRouter();
  const [s, setS] = useState<Settings | null>(null);
  const [weatherPreview, setWeatherPreview] = useState("");
  const [error, setError] = useState("");
  const [saved, setSaved] = useState(false);

  useEffect(() => {
    (async () => {
      try {
        await api("/api/auth/me");
        const data = await api<Settings>("/api/settings");
        setS(data);
      } catch {
        router.replace("/login");
      }
    })();
  }, [router]);

  async function onSave(e: FormEvent) {
    e.preventDefault();
    if (!s) return;
    setError("");
    setSaved(false);
    try {
      const data = await api<Settings>("/api/settings", {
        method: "PUT",
        body: JSON.stringify({
          timezone: s.timezone,
          default_emotion: s.default_emotion,
          weather_lat: s.weather_lat,
          weather_lon: s.weather_lon,
        }),
      });
      setS(data);
      setSaved(true);
    } catch (err) {
      setError(err instanceof Error ? err.message : "Gagal simpan");
    }
  }

  async function previewWeather() {
    try {
      const w = await api<{
        temperature_c: number;
        weather_description: string;
      }>("/api/weather");
      setWeatherPreview(`${w.temperature_c}°C · ${w.weather_description}`);
    } catch (err) {
      setError(err instanceof Error ? err.message : "Weather gagal");
    }
  }

  async function logout() {
    await api("/api/auth/logout", { method: "POST" });
    router.replace("/login");
  }

  if (!s) {
    return (
      <main>
        <p className="muted">Memuat settings...</p>
      </main>
    );
  }

  return (
    <main>
      <h1>Settings</h1>
      <p className="sub">Konfigurasi CMS & cuaca default.</p>

      <div className="card">
        <div className="row">
          <span>Gemini</span>
          <span className={`badge ${s.gemini_configured ? "online" : "offline"}`}>
            {s.gemini_configured ? "configured" : "missing key"}
          </span>
        </div>
        <p className="muted" style={{ marginTop: 8 }}>
          Model: {s.gemini_model}
        </p>
        <p className="muted">APP_URL: {s.app_url}</p>
      </div>

      <form className="stack" onSubmit={onSave}>
        <label className="muted">Timezone</label>
        <input value={s.timezone} onChange={(e) => setS({ ...s, timezone: e.target.value })} />
        <p className="muted" style={{ marginTop: 4 }}>
          Dipakai untuk salam (pagi/siang/sore/malam) saat sesi suara. Contoh: Asia/Jakarta.
        </p>

        <label className="muted">Default emotion</label>
        <select
          value={s.default_emotion}
          onChange={(e) => setS({ ...s, default_emotion: e.target.value })}
        >
          {emotions.map((em) => (
            <option key={em} value={em}>
              {em}
            </option>
          ))}
        </select>

        <label className="muted">Weather lat</label>
        <input value={s.weather_lat} onChange={(e) => setS({ ...s, weather_lat: e.target.value })} />

        <label className="muted">Weather lon</label>
        <input value={s.weather_lon} onChange={(e) => setS({ ...s, weather_lon: e.target.value })} />

        {error ? <p className="error">{error}</p> : null}
        {saved ? <p className="muted">Tersimpan.</p> : null}

        <button type="submit">Simpan</button>
        <button type="button" className="secondary" onClick={previewWeather}>
          Preview cuaca Open-Meteo
        </button>
        {weatherPreview ? <p className="card">{weatherPreview}</p> : null}
        <button type="button" className="danger" onClick={logout}>
          Logout
        </button>
      </form>
    </main>
  );
}

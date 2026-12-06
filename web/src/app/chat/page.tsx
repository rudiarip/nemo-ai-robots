"use client";

import { FormEvent, useEffect, useState } from "react";
import { useRouter } from "next/navigation";
import { api } from "@/lib/api";

type Msg = { role: "user" | "nemo"; text: string; emotion?: string };

export default function ChatPage() {
  const router = useRouter();
  const [message, setMessage] = useState("");
  const [msgs, setMsgs] = useState<Msg[]>([]);
  const [error, setError] = useState("");
  const [busy, setBusy] = useState(false);

  useEffect(() => {
    api("/api/auth/me").catch(() => router.replace("/login"));
  }, [router]);

  async function onSubmit(e: FormEvent) {
    e.preventDefault();
    if (!message.trim()) return;
    const userText = message.trim();
    setMessage("");
    setMsgs((m) => [...m, { role: "user", text: userText }]);
    setBusy(true);
    setError("");
    try {
      const reply = await api<{ text: string; emotion?: string }>("/api/chat/test", {
        method: "POST",
        body: JSON.stringify({ message: userText }),
      });
      setMsgs((m) => [...m, { role: "nemo", text: reply.text, emotion: reply.emotion }]);
    } catch (err) {
      setError(err instanceof Error ? err.message : "Gagal chat");
    } finally {
      setBusy(false);
    }
  }

  return (
    <main>
      <h1>Chat / Test</h1>
      <p className="sub">
        Chat ke Gemini. Kalau device online, emosi balasan ikut ke OLED. Contoh: &quot;kelihatan sedih
        dong&quot; / &quot;jadi marah&quot; / &quot;tidur aja&quot;.
      </p>

      <div className="stack" style={{ marginBottom: 14 }}>
        {msgs.map((m, i) => (
          <div className="card" key={i}>
            <div className="muted">{m.role === "user" ? "Kamu" : `Nemo${m.emotion ? ` · ${m.emotion}` : ""}`}</div>
            <p style={{ margin: "6px 0 0" }}>{m.text}</p>
          </div>
        ))}
      </div>

      {error ? <p className="error">{error}</p> : null}

      <form className="stack" onSubmit={onSubmit}>
        <textarea
          rows={3}
          placeholder="Tanya sesuatu..."
          value={message}
          onChange={(e) => setMessage(e.target.value)}
        />
        <button type="submit" disabled={busy}>
          {busy ? "Mengirim..." : "Kirim"}
        </button>
      </form>
    </main>
  );
}

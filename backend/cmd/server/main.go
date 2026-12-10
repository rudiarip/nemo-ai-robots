package main

import (
        "log"
        "net/http"
	"os"
	"path/filepath"
	"strconv"

        "github.com/rudiarip/nemo-ai-robots/backend/internal/api"
        "github.com/rudiarip/nemo-ai-robots/backend/internal/config"
        "github.com/rudiarip/nemo-ai-robots/backend/internal/db"
        "github.com/rudiarip/nemo-ai-robots/backend/internal/gemini"
        "github.com/rudiarip/nemo-ai-robots/backend/internal/ws"
)

func main() {
        loadDotEnv("../.env")
        loadDotEnv(".env")

        cfg := config.Load()
        store, err := db.Open(cfg.DatabasePath)
        if err != nil {
                log.Fatalf("db: %v", err)
        }
        defer store.Close()

	hub := ws.NewHub(store)
	g := gemini.New(cfg.GeminiAPIKey, cfg.GeminiModel)
	hub.EnableVoice(g, func() (float64, float64) {
		lat, lon := cfg.WeatherLat, cfg.WeatherLon
		if v := store.GetSetting("weather_lat", ""); v != "" {
			if f, err := strconv.ParseFloat(v, 64); err == nil {
				lat = f
			}
		}
		if v := store.GetSetting("weather_lon", ""); v != "" {
			if f, err := strconv.ParseFloat(v, 64); err == nil {
				lon = f
			}
		}
		return lat, lon
	})
	hub.EnableWeatherPush()
	srv := api.New(cfg, store, hub, g)

        log.Printf("nemo api listening on %s (gemini=%v)", cfg.HTTPAddr, g.Enabled())
        if err := http.ListenAndServe(cfg.HTTPAddr, srv.Handler()); err != nil {
                log.Fatal(err)
        }
}

// minimal .env loader (KEY=VAL), ignores export and quotes lightly
func loadDotEnv(path string) {
        data, err := os.ReadFile(path)
        if err != nil {
                // try repo root relative to cwd
                alt := filepath.Join("..", path)
                data, err = os.ReadFile(alt)
                if err != nil {
                        return
                }
        }
        lines := splitLines(string(data))
        for _, line := range lines {
                if line == "" || line[0] == '#' {
                        continue
                }
                key, val, ok := cutByte(line, '=')
                if !ok {
                        continue
                }
                if os.Getenv(key) == "" {
                        _ = os.Setenv(key, trimQuotes(val))
                }
        }
}

func splitLines(s string) []string {
        var out []string
        start := 0
        for i := 0; i < len(s); i++ {
                if s[i] == '\n' {
                        line := s[start:i]
                        if len(line) > 0 && line[len(line)-1] == '\r' {
                                line = line[:len(line)-1]
                        }
                        out = append(out, line)
                        start = i + 1
                }
        }
        if start < len(s) {
                out = append(out, s[start:])
        }
        return out
}

func cutByte(s string, sep byte) (string, string, bool) {
        for i := 0; i < len(s); i++ {
                if s[i] == sep {
                        return s[:i], s[i+1:], true
                }
        }
        return "", "", false
}

func trimQuotes(s string) string {
        if len(s) >= 2 {
                if (s[0] == '"' && s[len(s)-1] == '"') || (s[0] == '\'' && s[len(s)-1] == '\'') {
                        return s[1 : len(s)-1]
                }
        }
        return s
}

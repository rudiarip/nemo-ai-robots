package config

import (
        "os"
        "strconv"
)

type Config struct {
        HTTPAddr         string
        DatabasePath     string
        AdminPassword    string
        DeviceJWTSecret  string
        GeminiAPIKey     string
        GeminiModel      string
        AppURL           string
        CORSOrigin       string
        WeatherLat       float64
        WeatherLon       float64
        SessionCookieName string
}

func Load() Config {
        return Config{
                HTTPAddr:          getenv("HTTP_ADDR", ":8080"),
                DatabasePath:      getenv("DATABASE_PATH", "./data/nemo.json"),
                AdminPassword:     getenv("ADMIN_PASSWORD", "changeme"),
                DeviceJWTSecret:   getenv("DEVICE_JWT_SECRET", "dev-device-secret-change-me"),
                GeminiAPIKey:      os.Getenv("GEMINI_API_KEY"),
                GeminiModel:       getenv("GEMINI_MODEL", "gemini-2.5-flash-native-audio-preview-09-2025"),
                AppURL:            getenv("APP_URL", "http://localhost:3000"),
                CORSOrigin:        getenv("CORS_ORIGIN", "http://localhost:3000"),
                WeatherLat:        getenvFloat("WEATHER_LAT", -6.2),
                WeatherLon:        getenvFloat("WEATHER_LON", 106.8),
                SessionCookieName: "nemo_session",
        }
}

func getenv(k, def string) string {
        if v := os.Getenv(k); v != "" {
                return v
        }
        return def
}

func getenvFloat(k string, def float64) float64 {
        v := os.Getenv(k)
        if v == "" {
                return def
        }
        f, err := strconv.ParseFloat(v, 64)
        if err != nil {
                return def
        }
        return f
}

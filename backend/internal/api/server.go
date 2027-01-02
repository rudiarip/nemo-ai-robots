package api

import (
        "encoding/json"
        "net/http"
        "strconv"
        "time"

        "github.com/google/uuid"
        "github.com/rudiarip/nemo-ai-robots/backend/internal/auth"
        "github.com/rudiarip/nemo-ai-robots/backend/internal/config"
        "github.com/rudiarip/nemo-ai-robots/backend/internal/db"
        "github.com/rudiarip/nemo-ai-robots/backend/internal/gemini"
        "github.com/rudiarip/nemo-ai-robots/backend/internal/weather"
        "github.com/rudiarip/nemo-ai-robots/backend/internal/ws"
)

type Server struct {
        Cfg    config.Config
        Store  *db.Store
        Hub    *ws.Hub
        Gemini *gemini.LiveClient
        Mux    *http.ServeMux
}

func New(cfg config.Config, store *db.Store, hub *ws.Hub, g *gemini.LiveClient) *Server {
        s := &Server{Cfg: cfg, Store: store, Hub: hub, Gemini: g, Mux: http.NewServeMux()}
        s.routes()
        return s
}

func (s *Server) Handler() http.Handler {
        return s.withCORS(s.Mux)
}

func (s *Server) routes() {
        s.Mux.HandleFunc("GET /healthz", s.handleHealth)
        s.Mux.HandleFunc("POST /api/auth/login", s.handleLogin)
        s.Mux.HandleFunc("POST /api/auth/logout", s.handleLogout)
        s.Mux.HandleFunc("GET /api/auth/me", s.handleMe)

        s.Mux.HandleFunc("GET /api/devices", s.requireAuth(s.handleListDevices))
        s.Mux.HandleFunc("POST /api/devices", s.requireAuth(s.handleCreateDevice))
        s.Mux.HandleFunc("PATCH /api/devices/{id}", s.requireAuth(s.handleUpdateDevice))
        s.Mux.HandleFunc("DELETE /api/devices/{id}", s.requireAuth(s.handleDeleteDevice))
        s.Mux.HandleFunc("POST /api/devices/{id}/command", s.requireAuth(s.handleDeviceCommand))

        s.Mux.HandleFunc("GET /api/settings", s.requireAuth(s.handleGetSettings))
        s.Mux.HandleFunc("PUT /api/settings", s.requireAuth(s.handlePutSettings))

        s.Mux.HandleFunc("GET /api/weather", s.handleWeather)
        s.Mux.HandleFunc("POST /api/chat/test", s.requireAuth(s.handleChatTest))

        s.Mux.HandleFunc("GET /ws/device", s.Hub.HandleDevice)
}

func (s *Server) withCORS(next http.Handler) http.Handler {
        return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
                origin := s.Cfg.CORSOrigin
                if origin == "" {
                        origin = "*"
                }
                w.Header().Set("Access-Control-Allow-Origin", origin)
                w.Header().Set("Access-Control-Allow-Credentials", "true")
                w.Header().Set("Access-Control-Allow-Headers", "Content-Type")
                w.Header().Set("Access-Control-Allow-Methods", "GET,POST,PUT,PATCH,DELETE,OPTIONS")
                if r.Method == http.MethodOptions {
                        w.WriteHeader(http.StatusNoContent)
                        return
                }
                next.ServeHTTP(w, r)
        })
}

func writeJSON(w http.ResponseWriter, status int, v any) {
        w.Header().Set("Content-Type", "application/json")
        w.WriteHeader(status)
        _ = json.NewEncoder(w).Encode(v)
}

func (s *Server) handleHealth(w http.ResponseWriter, r *http.Request) {
        writeJSON(w, http.StatusOK, map[string]any{
                "ok":            true,
                "gemini":        s.Gemini.Enabled(),
                "gemini_model":  s.Cfg.GeminiModel,
        })
}

func (s *Server) handleLogin(w http.ResponseWriter, r *http.Request) {
        var body struct {
                Password string `json:"password"`
        }
        if err := json.NewDecoder(r.Body).Decode(&body); err != nil {
                writeJSON(w, http.StatusBadRequest, map[string]string{"error": "invalid json"})
                return
        }
        if !auth.CheckPassword(body.Password, s.Cfg.AdminPassword) {
                writeJSON(w, http.StatusUnauthorized, map[string]string{"error": "invalid password"})
                return
        }
        tok, err := auth.SessionToken()
        if err != nil {
                writeJSON(w, http.StatusInternalServerError, map[string]string{"error": "token"})
                return
        }
        if err := s.Store.CreateSession(tok, 7*24*time.Hour); err != nil {
                writeJSON(w, http.StatusInternalServerError, map[string]string{"error": "session"})
                return
        }
        http.SetCookie(w, &http.Cookie{
                Name:     s.Cfg.SessionCookieName,
                Value:    tok,
                Path:     "/",
                HttpOnly: true,
                SameSite: http.SameSiteLaxMode,
                MaxAge:   int((7 * 24 * time.Hour).Seconds()),
        })
        writeJSON(w, http.StatusOK, map[string]any{"ok": true})
}

func (s *Server) handleLogout(w http.ResponseWriter, r *http.Request) {
        if c, err := r.Cookie(s.Cfg.SessionCookieName); err == nil {
                _ = s.Store.DeleteSession(c.Value)
        }
        http.SetCookie(w, &http.Cookie{Name: s.Cfg.SessionCookieName, Value: "", Path: "/", MaxAge: -1})
        writeJSON(w, http.StatusOK, map[string]any{"ok": true})
}

func (s *Server) handleMe(w http.ResponseWriter, r *http.Request) {
        if !s.authed(r) {
                writeJSON(w, http.StatusUnauthorized, map[string]string{"error": "unauthorized"})
                return
        }
        writeJSON(w, http.StatusOK, map[string]any{"ok": true, "role": "admin"})
}

func (s *Server) authed(r *http.Request) bool {
        c, err := r.Cookie(s.Cfg.SessionCookieName)
        if err != nil || c.Value == "" {
                return false
        }
        return s.Store.ValidSession(c.Value)
}

func (s *Server) requireAuth(next http.HandlerFunc) http.HandlerFunc {
        return func(w http.ResponseWriter, r *http.Request) {
                if !s.authed(r) {
                        writeJSON(w, http.StatusUnauthorized, map[string]string{"error": "unauthorized"})
                        return
                }
                next(w, r)
        }
}

func (s *Server) handleListDevices(w http.ResponseWriter, r *http.Request) {
        list, err := s.Store.ListDevices(s.Hub.OnlineMap())
        if err != nil {
                writeJSON(w, http.StatusInternalServerError, map[string]string{"error": err.Error()})
                return
        }
        if list == nil {
                list = []db.Device{}
        }
        writeJSON(w, http.StatusOK, map[string]any{"devices": list})
}

func (s *Server) handleCreateDevice(w http.ResponseWriter, r *http.Request) {
        var body struct {
                Name         string                 `json:"name"`
                DeviceType   string                 `json:"device_type"`
                Capabilities *db.DeviceCapabilities `json:"capabilities"`
        }
        if err := json.NewDecoder(r.Body).Decode(&body); err != nil || body.Name == "" {
                writeJSON(w, http.StatusBadRequest, map[string]string{"error": "name required"})
                return
        }
        token, err := auth.RandomToken(24)
        if err != nil {
                writeJSON(w, http.StatusInternalServerError, map[string]string{"error": "token"})
                return
        }
        id := uuid.NewString()
        d, err := s.Store.CreateDeviceWithOptions(id, body.Name, token, body.DeviceType, body.Capabilities)
        if err != nil {
                writeJSON(w, http.StatusInternalServerError, map[string]string{"error": err.Error()})
                return
        }
        writeJSON(w, http.StatusCreated, d)
}

func (s *Server) handleUpdateDevice(w http.ResponseWriter, r *http.Request) {
        id := r.PathValue("id")
        var body struct {
                DeviceType   string                 `json:"device_type"`
                Capabilities *db.DeviceCapabilities `json:"capabilities"`
                Config       *db.DeviceConfig       `json:"config"`
        }
        if err := json.NewDecoder(r.Body).Decode(&body); err != nil {
                writeJSON(w, http.StatusBadRequest, map[string]string{"error": "invalid json"})
                return
        }
        d, err := s.Store.UpdateDeviceOptions(id, body.DeviceType, body.Capabilities, body.Config)
        if err != nil {
                writeJSON(w, http.StatusNotFound, map[string]string{"error": "not found"})
                return
        }
        s.Hub.UpdateDeviceCapabilities(d.ID, d.EffectiveDeviceType(), d.EffectiveCapabilities())
        s.Hub.UpdateDeviceConfig(d.ID, d.EffectiveConfig())
        writeJSON(w, http.StatusOK, d)
}

func (s *Server) handleDeleteDevice(w http.ResponseWriter, r *http.Request) {
        id := r.PathValue("id")
        if err := s.Store.DeleteDevice(id); err != nil {
                writeJSON(w, http.StatusNotFound, map[string]string{"error": "not found"})
                return
        }
        writeJSON(w, http.StatusOK, map[string]any{"ok": true})
}

func (s *Server) handleDeviceCommand(w http.ResponseWriter, r *http.Request) {
        id := r.PathValue("id")
        var body map[string]any
        if err := json.NewDecoder(r.Body).Decode(&body); err != nil {
                writeJSON(w, http.StatusBadRequest, map[string]string{"error": "invalid json"})
                return
        }
        if err := s.Hub.SendJSON(id, body); err != nil {
                writeJSON(w, http.StatusConflict, map[string]string{"error": err.Error()})
                return
        }
        writeJSON(w, http.StatusOK, map[string]any{"ok": true})
}

func (s *Server) handleGetSettings(w http.ResponseWriter, r *http.Request) {
        lat := s.Store.GetSetting("weather_lat", formatFloat(s.Cfg.WeatherLat))
        lon := s.Store.GetSetting("weather_lon", formatFloat(s.Cfg.WeatherLon))
        writeJSON(w, http.StatusOK, map[string]any{
                "timezone":         s.Store.GetSetting("timezone", "Asia/Jakarta"),
                "default_emotion":  s.Store.GetSetting("default_emotion", "happy"),
                "weather_lat":      lat,
                "weather_lon":      lon,
                "gemini_configured": s.Gemini.Enabled(),
                "gemini_model":     s.Cfg.GeminiModel,
                "app_url":          s.Cfg.AppURL,
        })
}

func (s *Server) handlePutSettings(w http.ResponseWriter, r *http.Request) {
        var body map[string]string
        if err := json.NewDecoder(r.Body).Decode(&body); err != nil {
                writeJSON(w, http.StatusBadRequest, map[string]string{"error": "invalid json"})
                return
        }
        for _, k := range []string{"timezone", "default_emotion", "weather_lat", "weather_lon"} {
                if v, ok := body[k]; ok {
                        _ = s.Store.SetSetting(k, v)
                }
        }
        s.handleGetSettings(w, r)
}

func (s *Server) handleWeather(w http.ResponseWriter, r *http.Request) {
        lat := s.Cfg.WeatherLat
        lon := s.Cfg.WeatherLon
        if v := r.URL.Query().Get("lat"); v != "" {
                if f, err := strconv.ParseFloat(v, 64); err == nil {
                        lat = f
                }
        }
        if v := r.URL.Query().Get("lon"); v != "" {
                if f, err := strconv.ParseFloat(v, 64); err == nil {
                        lon = f
                }
        }
        // prefer stored settings when no query
        if r.URL.Query().Get("lat") == "" {
                if v := s.Store.GetSetting("weather_lat", ""); v != "" {
                        if f, err := strconv.ParseFloat(v, 64); err == nil {
                                lat = f
                        }
                }
        }
        if r.URL.Query().Get("lon") == "" {
                if v := s.Store.GetSetting("weather_lon", ""); v != "" {
                        if f, err := strconv.ParseFloat(v, 64); err == nil {
                                lon = f
                        }
                }
        }
        res, err := weather.Fetch(lat, lon)
        if err != nil {
                writeJSON(w, http.StatusBadGateway, map[string]string{"error": err.Error()})
                return
        }
        writeJSON(w, http.StatusOK, res)
}

func (s *Server) handleChatTest(w http.ResponseWriter, r *http.Request) {
        var body struct {
                Message string `json:"message"`
        }
        if err := json.NewDecoder(r.Body).Decode(&body); err != nil || body.Message == "" {
                writeJSON(w, http.StatusBadRequest, map[string]string{"error": "message required"})
                return
        }
        reply, err := s.Gemini.AskText(r.Context(), body.Message)
        if err != nil {
                writeJSON(w, http.StatusServiceUnavailable, map[string]string{"error": err.Error()})
                return
        }

        // Push emotion to every online device so Chat can drive the OLED face.
        if reply.Emotion != "" {
                for id, online := range s.Hub.OnlineMap() {
                        if !online {
                                continue
                        }
                        _ = s.Hub.SendJSON(id, map[string]string{
                                "type":    "set_emotion",
                                "emotion": reply.Emotion,
                        })
                }
        }

        writeJSON(w, http.StatusOK, reply)
}

func formatFloat(f float64) string {
        return strconv.FormatFloat(f, 'f', 6, 64)
}

package ws

import (
        "encoding/json"
        "log"
        "net/http"
        "sync"
        "time"

        "github.com/gorilla/websocket"
        "github.com/rudiarip/nemo-ai-robots/backend/internal/db"
)

var upgrader = websocket.Upgrader{
        CheckOrigin: func(r *http.Request) bool { return true },
        ReadBufferSize:  4096,
        WriteBufferSize: 4096,
}

type Hub struct {
        store   *db.Store
        mu      sync.RWMutex
        online  map[string]*websocket.Conn // deviceID -> conn
}

func NewHub(store *db.Store) *Hub {
        return &Hub{
                store:  store,
                online: make(map[string]*websocket.Conn),
        }
}

func (h *Hub) OnlineMap() map[string]bool {
        h.mu.RLock()
        defer h.mu.RUnlock()
        out := make(map[string]bool, len(h.online))
        for id := range h.online {
                out[id] = true
        }
        return out
}

func (h *Hub) IsOnline(id string) bool {
        h.mu.RLock()
        defer h.mu.RUnlock()
        _, ok := h.online[id]
        return ok
}

func (h *Hub) SendJSON(deviceID string, v any) error {
        h.mu.RLock()
        conn := h.online[deviceID]
        h.mu.RUnlock()
        if conn == nil {
                return errOffline
        }
        return conn.WriteJSON(v)
}

var errOffline = &offlineError{}

type offlineError struct{}

func (e *offlineError) Error() string { return "device offline" }

type envelope struct {
        Type  string          `json:"type"`
        Token string          `json:"token,omitempty"`
        Raw   json.RawMessage `json:"-"`
}

func (h *Hub) HandleDevice(w http.ResponseWriter, r *http.Request) {
        conn, err := upgrader.Upgrade(w, r, nil)
        if err != nil {
                log.Printf("ws upgrade: %v", err)
                return
        }
        defer conn.Close()

        _ = conn.SetReadDeadline(time.Now().Add(30 * time.Second))
        var authMsg struct {
                Type  string `json:"type"`
                Token string `json:"token"`
        }
        if err := conn.ReadJSON(&authMsg); err != nil || authMsg.Type != "auth" || authMsg.Token == "" {
                _ = conn.WriteJSON(map[string]string{"type": "auth_error", "message": "expected auth"})
                return
        }
        device, err := h.store.FindDeviceByToken(authMsg.Token)
        if err != nil {
                _ = conn.WriteJSON(map[string]string{"type": "auth_error", "message": "invalid token"})
                return
        }
        _ = conn.WriteJSON(map[string]string{"type": "auth_ok", "device_id": device.ID})

        h.mu.Lock()
        if old := h.online[device.ID]; old != nil {
                _ = old.Close()
        }
        h.online[device.ID] = conn
        h.mu.Unlock()
        _ = h.store.TouchDevice(device.ID)
        log.Printf("device online: %s (%s)", device.Name, device.ID)

        defer func() {
                h.mu.Lock()
                if h.online[device.ID] == conn {
                        delete(h.online, device.ID)
                }
                h.mu.Unlock()
                log.Printf("device offline: %s", device.ID)
        }()

        for {
                _ = conn.SetReadDeadline(time.Now().Add(90 * time.Second))
                mt, data, err := conn.ReadMessage()
                if err != nil {
                        return
                }
                _ = h.store.TouchDevice(device.ID)
                if mt == websocket.BinaryMessage {
                        // PCM audio from device — forward to Gemini Live in later iteration
                        log.Printf("device %s audio chunk %d bytes", device.ID, len(data))
                        continue
                }
                var msg map[string]any
                if err := json.Unmarshal(data, &msg); err != nil {
                        continue
                }
                typ, _ := msg["type"].(string)
                switch typ {
                case "heartbeat":
                        _ = conn.WriteJSON(map[string]string{"type": "heartbeat_ack"})
                case "state":
                        log.Printf("device %s state: %v", device.ID, msg)
                case "session_start":
                        _ = conn.WriteJSON(map[string]string{"type": "session_start_ack"})
                case "session_end":
                        _ = conn.WriteJSON(map[string]string{"type": "session_end_ack"})
                default:
                        log.Printf("device %s msg type=%s", device.ID, typ)
                }
        }
}

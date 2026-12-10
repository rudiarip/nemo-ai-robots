package ws

import (
	"net/http"
	"net/http/httptest"
	"path/filepath"
	"strings"
	"sync/atomic"
	"testing"
	"time"

	"github.com/gorilla/websocket"
	"github.com/rudiarip/nemo-ai-robots/backend/internal/db"
	"github.com/rudiarip/nemo-ai-robots/backend/internal/weather"
)

func TestHubPushesWeather(t *testing.T) {
	store, err := db.Open(filepath.Join(t.TempDir(), "nemo.json"))
	if err != nil {
		t.Fatal(err)
	}
	defer store.Close()
	_, _ = store.CreateDeviceWithID("dev1", "desk", "tok123")

	var fetches atomic.Int32
	hub := NewHub(store)
	hub.fetchWeather = func(lat, lon float64) (weather.Result, error) {
		fetches.Add(1)
		return weather.Result{TemperatureC: 29.4, WeatherCode: 3, WeatherDescription: "berawan", WindSpeedKmh: 5}, nil
	}
	hub.EnableWeatherPush()
	hsrv := httptest.NewServer(http.HandlerFunc(hub.HandleDevice))
	defer hsrv.Close()

	dev, _, err := websocket.DefaultDialer.Dial("ws"+strings.TrimPrefix(hsrv.URL, "http"), nil)
	if err != nil {
		t.Fatal(err)
	}
	defer dev.Close()
	_ = dev.WriteJSON(map[string]string{"type": "auth", "token": "tok123"})

	next := func(want string) map[string]any {
		t.Helper()
		for i := 0; i < 5; i++ {
			_ = dev.SetReadDeadline(time.Now().Add(3 * time.Second))
			var m map[string]any
			if err := dev.ReadJSON(&m); err != nil {
				t.Fatalf("waiting for %s: %v", want, err)
			}
			if m["type"] == want {
				return m
			}
		}
		t.Fatalf("never saw %s", want)
		return nil
	}

	m := next("weather") // pushed right after auth
	if m["temp"].(float64) != 29.4 || m["code"].(float64) != 3 || m["desc"] != "berawan" {
		t.Fatalf("bad weather payload: %v", m)
	}

	// A request is answered from the cache (no second upstream fetch).
	_ = dev.WriteJSON(map[string]string{"type": "weather_request"})
	next("weather")
	if n := fetches.Load(); n != 1 {
		t.Fatalf("expected 1 upstream fetch (cached), got %d", n)
	}
}

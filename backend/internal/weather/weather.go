package weather

import (
        "encoding/json"
        "fmt"
        "net/http"
        "time"
)

type Result struct {
        Latitude            float64 `json:"latitude"`
        Longitude           float64 `json:"longitude"`
        TemperatureC        float64 `json:"temperature_c"`
        WeatherCode         int     `json:"weather_code"`
        WeatherDescription  string  `json:"weather_description"`
        WindSpeedKmh        float64 `json:"wind_speed_kmh"`
        FetchedAt           string  `json:"fetched_at"`
}

func Fetch(lat, lon float64) (Result, error) {
        url := fmt.Sprintf(
                "https://api.open-meteo.com/v1/forecast?latitude=%f&longitude=%f&current=temperature_2m,weather_code,wind_speed_10m",
                lat, lon,
        )
        // Armbian/WAN to Open-Meteo can be slow; 8s was timing out on cold start.
        client := &http.Client{Timeout: 15 * time.Second}
        resp, err := client.Get(url)
        if err != nil {
                return Result{}, err
        }
        defer resp.Body.Close()
        if resp.StatusCode != http.StatusOK {
                return Result{}, fmt.Errorf("open-meteo status %d", resp.StatusCode)
        }
        var raw struct {
                Latitude  float64 `json:"latitude"`
                Longitude float64 `json:"longitude"`
                Current   struct {
                        Temperature float64 `json:"temperature_2m"`
                        WeatherCode int     `json:"weather_code"`
                        WindSpeed   float64 `json:"wind_speed_10m"`
                } `json:"current"`
        }
        if err := json.NewDecoder(resp.Body).Decode(&raw); err != nil {
                return Result{}, err
        }
        return Result{
                Latitude:           raw.Latitude,
                Longitude:          raw.Longitude,
                TemperatureC:       raw.Current.Temperature,
                WeatherCode:        raw.Current.WeatherCode,
                WeatherDescription: describe(raw.Current.WeatherCode),
                WindSpeedKmh:       raw.Current.WindSpeed,
                FetchedAt:          time.Now().UTC().Format(time.RFC3339),
        }, nil
}

func describe(code int) string {
        switch code {
        case 0:
                return "cerah"
        case 1, 2, 3:
                return "berawan"
        case 45, 48:
                return "berkabut"
        case 51, 53, 55, 56, 57:
                return "gerimis"
        case 61, 63, 65, 66, 67, 80, 81, 82:
                return "hujan"
        case 71, 73, 75, 77, 85, 86:
                return "salju"
        case 95, 96, 99:
                return "badai"
        default:
                return "tidak diketahui"
        }
}

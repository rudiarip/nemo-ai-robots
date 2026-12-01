#include <stdio.h>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"

#include "mpu_stub.h"
#include "oled_stub.h"
#include "pins.h"
#include "touch_stub.h"
#include "ws_client_stub.h"

static const char *TAG = "nemo";

/* Set before build, or replace with NVS provisioning. */
#ifndef NEMO_WIFI_SSID
#define NEMO_WIFI_SSID "YOUR_WIFI"
#endif
#ifndef NEMO_WIFI_PASS
#define NEMO_WIFI_PASS "YOUR_PASSWORD"
#endif

static void wifi_init_sta(void)
{
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    wifi_config_t wifi_config = {0};
    snprintf((char *)wifi_config.sta.ssid, sizeof(wifi_config.sta.ssid), "%s", NEMO_WIFI_SSID);
    snprintf((char *)wifi_config.sta.password, sizeof(wifi_config.sta.password), "%s", NEMO_WIFI_PASS);

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_config));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_ERROR_CHECK(esp_wifi_connect());
    ESP_LOGI(TAG, "wifi connecting to %s", NEMO_WIFI_SSID);
}

static void app_loop(void *arg)
{
    (void)arg;
    static const char *emotions[] = {
        "happy", "sad", "surprised", "sleepy", "angry", "love", "suspicious", "dizzy"};
    int emotion_idx = 0;

    while (1) {
        if (touch_was_pressed()) {
            emotion_idx = (emotion_idx + 1) % 8;
            oled_set_emotion(emotions[emotion_idx]);
            ESP_LOGI(TAG, "touch -> cycle emotion");
        }
        if (mpu_shake_detected()) {
            oled_set_emotion("dizzy");
            ESP_LOGI(TAG, "shake -> dizzy");
        }
        oled_tick();
        ws_client_loop();
        vTaskDelay(pdMS_TO_TICKS(50));
    }
}

void app_main(void)
{
    ESP_LOGI(TAG, "Nemo DeskBuddy firmware scaffold");
    ESP_LOGI(TAG, "I2S mic WS=%d SCK=%d SD=%d | amp BCLK=%d LRC=%d DIN=%d",
             PIN_I2S_MIC_WS, PIN_I2S_MIC_SCK, PIN_I2S_MIC_SD,
             PIN_I2S_AMP_BCLK, PIN_I2S_AMP_LRC, PIN_I2S_AMP_DIN);

    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ESP_ERROR_CHECK(nvs_flash_init());
    }

    wifi_init_sta();
    oled_init();
    mpu_init();
    touch_init();
    ws_client_start();
    oled_set_clock("09:40");

    xTaskCreate(app_loop, "app_loop", 4096, NULL, 5, NULL);
}

#include "oled_stub.h"

#include <stdio.h>
#include <string.h>

#include "esp_log.h"

static const char *TAG = "oled";
static char s_emotion[16] = "happy";
static char s_clock[8] = "--:--";

void oled_init(void)
{
    ESP_LOGI(TAG, "OLED stub init (SSD1306 I2C) emotion=%s", s_emotion);
}

void oled_set_emotion(const char *emotion)
{
    if (!emotion) {
        return;
    }
    snprintf(s_emotion, sizeof(s_emotion), "%s", emotion);
    ESP_LOGI(TAG, "emotion -> %s", s_emotion);
}

void oled_set_clock(const char *hhmm)
{
    if (!hhmm) {
        return;
    }
    snprintf(s_clock, sizeof(s_clock), "%s", hhmm);
    ESP_LOGI(TAG, "clock -> %s", s_clock);
}

void oled_tick(void)
{
    /* Placeholder: draw eyes + clock on SSD1306 in a later revision. */
    ESP_LOGD(TAG, "frame emotion=%s clock=%s", s_emotion, s_clock);
}

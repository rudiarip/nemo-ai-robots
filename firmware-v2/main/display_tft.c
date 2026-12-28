#include "display_tft.h"

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "driver/spi_master.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "pins_v2.h"

static const char *TAG = "tft_v2";
static esp_lcd_panel_handle_t s_panel = NULL;

/* Strip buffer (240 x 20 px RGB565 = 9.6 KB) — hemat RAM tanpa PSRAM */
#define STRIP_H 20
static uint16_t s_strip[TFT_WIDTH * STRIP_H];

typedef enum {
    EMO_HAPPY = 0,
    EMO_LAUGH,
    EMO_LOVE,
    EMO_WINK,
    EMO_COOL,
    EMO_SURPRISED,
    EMO_SCARED,
    EMO_SUSPICIOUS,
    EMO_ANGRY,
    EMO_SAD,
    EMO_SHY,
    EMO_DIZZY,
    EMO_COLD,
    EMO_BORED,
} nemo_emo_t;

typedef enum {
    MODE_FACE = 0,
    MODE_CLOCK,
    MODE_WEATHER,
} nemo_mode_t;

static nemo_emo_t s_emo = EMO_HAPPY;
static nemo_mode_t s_mode = MODE_FACE;
static bool s_sleeping = false;
static bool s_speaking = false;
static bool s_listening = false;
static bool s_dirty = true;
static float s_weather_temp = 0.0f;
static float s_weather_wind = 0.0f;
static char s_weather_desc[32] = "";
static int64_t s_last_anim_ms = 0;
static int s_anim_phase = 0;

static inline uint16_t rgb565(uint8_t r, uint8_t g, uint8_t b)
{
    uint16_t v = ((uint16_t)(r & 0xF8) << 8) | ((uint16_t)(g & 0xFC) << 3) | (b >> 3);
    /* Byte-swap untuk SPI big-endian ST7789 */
    return (uint16_t)((v >> 8) | (v << 8));
}

static nemo_emo_t parse_emotion(const char *e)
{
    if (!e) return EMO_HAPPY;
    if (strcmp(e, "laugh") == 0) return EMO_LAUGH;
    if (strcmp(e, "love") == 0) return EMO_LOVE;
    if (strcmp(e, "wink") == 0) return EMO_WINK;
    if (strcmp(e, "cool") == 0) return EMO_COOL;
    if (strcmp(e, "surprised") == 0) return EMO_SURPRISED;
    if (strcmp(e, "scared") == 0) return EMO_SCARED;
    if (strcmp(e, "suspicious") == 0) return EMO_SUSPICIOUS;
    if (strcmp(e, "angry") == 0) return EMO_ANGRY;
    if (strcmp(e, "sad") == 0) return EMO_SAD;
    if (strcmp(e, "shy") == 0) return EMO_SHY;
    if (strcmp(e, "dizzy") == 0) return EMO_DIZZY;
    if (strcmp(e, "cold") == 0) return EMO_COLD;
    if (strcmp(e, "bored") == 0) return EMO_BORED;
    return EMO_HAPPY;
}

static uint16_t eye_color_for_emo(nemo_emo_t e)
{
    switch (e) {
    case EMO_LOVE:       return rgb565(255, 80, 140);
    case EMO_ANGRY:      return rgb565(255, 65, 50);
    case EMO_COLD:       return rgb565(120, 230, 255);
    case EMO_SAD:        return rgb565(100, 175, 255);
    case EMO_LAUGH:      return rgb565(255, 220, 70);
    case EMO_COOL:       return rgb565(70, 255, 190);
    case EMO_SURPRISED:  return rgb565(255, 240, 130);
    default:             return rgb565(0, 225, 255); /* Cyan khas Nemo */
    }
}

static bool in_rounded_rect(int x, int y, int cx, int cy, int hw, int hh, int r)
{
    int dx = abs(x - cx) - (hw - r);
    int dy = abs(y - cy) - (hh - r);
    if (dx <= 0 && dy <= 0) return true;
    if (dx < 0) dx = 0;
    if (dy < 0) dy = 0;
    return (dx * dx + dy * dy) <= (r * r);
}

static bool in_heart(int x, int y, int cx, int cy, int size)
{
    float nx = (float)(x - cx) / (float)size;
    float ny = -(float)(y - cy) / (float)size + 0.15f;
    float a = nx * nx + ny * ny - 1.0f;
    return (a * a * a - nx * nx * ny * ny * ny) <= 0.0f;
}

static uint16_t shade_face_pixel(int x, int y)
{
    const uint16_t bg = rgb565(6, 10, 18);
    if (s_sleeping) {
        /* Mata tertutup tipis */
        bool eye_l = abs(y - 115) < 4 && abs(x - 74) < 30;
        bool eye_r = abs(y - 115) < 4 && abs(x - 166) < 30;
        if (eye_l || eye_r) return rgb565(90, 140, 180);
        /* Efek garis Zzz sederhana yang mengapung */
        int zy = 58 - (s_anim_phase % 12);
        bool z_top = (y >= zy && y < zy + 4 && x >= 175 && x <= 198);
        bool z_bot = (y >= zy + 16 && y < zy + 20 && x >= 175 && x <= 198);
        bool z_diag = (y >= zy && y <= zy + 19 && abs((x - 175) - (zy + 19 - y)) < 3);
        if (z_top || z_bot || z_diag) return rgb565(130, 180, 230);
        return bg;
    }

    uint16_t fg = eye_color_for_emo(s_emo);
    int eye_h = 38;
    int eye_w = 34;
    int r = 14;
    int bob = s_speaking ? ((s_anim_phase % 2) * 3) : 0;
    int blink = (!s_speaking && (s_anim_phase % 20 == 0));

    if (blink) {
        eye_h = 4;
        r = 2;
    } else if (s_emo == EMO_SURPRISED || s_emo == EMO_SCARED) {
        eye_h = 46;
        eye_w = 38;
    } else if (s_emo == EMO_BORED || s_emo == EMO_SUSPICIOUS) {
        eye_h = 18;
    } else if (s_emo == EMO_COOL) {
        eye_h = 20;
    }

    /* Love: 2 hati merah muda */
    if (s_emo == EMO_LOVE) {
        if (in_heart(x, y, 74, 112 + bob, 26) || in_heart(x, y, 166, 112 + bob, 26)) {
            return fg;
        }
    } else {
        int lh = (s_emo == EMO_WINK) ? 6 : eye_h;
        if (in_rounded_rect(x, y, 74, 112 + bob, eye_w, lh, r) ||
            in_rounded_rect(x, y, 166, 112 + bob, eye_w, eye_h, r)) {
            /* Alis miring untuk angry / sad */
            if (s_emo == EMO_ANGRY) {
                if (x < 120 && y < 78 + (x - 40) / 3) return bg;
                if (x >= 120 && y < 78 + (200 - x) / 3) return bg;
            } else if (s_emo == EMO_SAD) {
                if (x < 120 && y < 86 + (110 - x) / 3) return bg;
                if (x >= 120 && y < 86 + (x - 130) / 3) return bg;
            }
            return fg;
        }
    }

    /* Pipi merona untuk shy / love */
    if (s_emo == EMO_SHY || s_emo == EMO_LOVE) {
        int dl = (x - 46) * (x - 46) + (y - 160) * (y - 160);
        int dr = (x - 194) * (x - 194) + (y - 160) * (y - 160);
        if (dl < 225 || dr < 225) return rgb565(255, 110, 140);
    }

    /* Indikator mulut saat speaking atau listening */
    if (s_speaking) {
        int mh = 6 + (s_anim_phase % 3) * 5;
        if (in_rounded_rect(x, y, 120, 182, 22, mh, 5)) return rgb565(255, 255, 255);
    } else if (s_listening) {
        int pr = 6 + (s_anim_phase % 4) * 2;
        if ((x - 120) * (x - 120) + (y - 192) * (y - 192) <= pr * pr) {
            return rgb565(80, 255, 140);
        }
    }

    return bg;
}

static uint16_t shade_alt_mode_pixel(int x, int y)
{
    const uint16_t bg = (s_mode == MODE_WEATHER) ? rgb565(10, 22, 42) : rgb565(12, 16, 26);
    uint16_t accent = (s_mode == MODE_WEATHER) ? rgb565(255, 200, 60) : rgb565(0, 220, 255);
    /* Bingkai aksen minimalis untuk mode clock/weather (placeholder visual tajam) */
    if (x < 10 || x >= TFT_WIDTH - 10 || y < 10 || y >= TFT_HEIGHT - 10) return bg;
    if (in_rounded_rect(x, y, 120, 120, 102, 102, 24) &&
        !in_rounded_rect(x, y, 120, 120, 96, 96, 20)) {
        return accent;
    }
    if (s_mode == MODE_WEATHER) {
        int d = (x - 120) * (x - 120) + (y - 96) * (y - 96);
        if (d <= 28 * 28) return rgb565(255, 200, 50);
    } else {
        /* Dial jam analog sederhana */
        int d = (x - 120) * (x - 120) + (y - 120) * (y - 120);
        if (d <= 6 * 6) return accent;
        if (abs(x - 120) < 3 && y >= 68 && y <= 120) return rgb565(255, 255, 255);
        if (abs(y - 120) < 3 && x >= 120 && x <= 168) return accent;
    }
    return bg;
}

static void render_frame(void)
{
    if (!s_panel) return;
    for (int y0 = 0; y0 < TFT_HEIGHT; y0 += STRIP_H) {
        for (int row = 0; row < STRIP_H; row++) {
            int y = y0 + row;
            uint16_t *line = s_strip + row * TFT_WIDTH;
            for (int x = 0; x < TFT_WIDTH; x++) {
                line[x] = (s_mode == MODE_FACE) ? shade_face_pixel(x, y) : shade_alt_mode_pixel(x, y);
            }
        }
        esp_lcd_panel_draw_bitmap(s_panel, 0, y0, TFT_WIDTH, y0 + STRIP_H, s_strip);
    }
    s_dirty = false;
}

void display_tft_init(void)
{
    spi_bus_config_t buscfg = {
        .sclk_io_num = PIN_TFT_SCK,
        .mosi_io_num = PIN_TFT_MOSI,
        .miso_io_num = -1,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = TFT_WIDTH * STRIP_H * sizeof(uint16_t),
    };
    if (spi_bus_initialize(SPI2_HOST, &buscfg, SPI_DMA_CH_AUTO) != ESP_OK) {
        ESP_LOGW(TAG, "SPI init failed (OK if TFT not wired yet)");
        return;
    }

    esp_lcd_panel_io_handle_t io_handle = NULL;
    esp_lcd_panel_io_spi_config_t io_config = {
        .dc_gpio_num = PIN_TFT_DC,
        .cs_gpio_num = -1,
        .pclk_hz = 40 * 1000 * 1000,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
        .spi_mode = 3,
        .trans_queue_depth = 10,
    };
    if (esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)SPI2_HOST, &io_config, &io_handle) != ESP_OK) {
        ESP_LOGW(TAG, "panel IO init failed");
        return;
    }

    esp_lcd_panel_dev_config_t panel_config = {
        .reset_gpio_num = PIN_TFT_RST,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
    };
    if (esp_lcd_new_panel_st7789(io_handle, &panel_config, &s_panel) != ESP_OK) {
        ESP_LOGW(TAG, "ST7789 panel init failed");
        return;
    }
    esp_lcd_panel_reset(s_panel);
    esp_lcd_panel_init(s_panel);
    esp_lcd_panel_invert_color(s_panel, true);
    esp_lcd_panel_disp_on_off(s_panel, true);

    s_dirty = true;
    render_frame();
    ESP_LOGI(TAG, "ST7789 240x240 animated face renderer ready");
}

void display_tft_set_emotion(const char *emotion)
{
    s_emo = parse_emotion(emotion);
    s_sleeping = false;
    s_dirty = true;
}

void display_tft_set_mode(const char *mode)
{
    if (!mode || strcmp(mode, "face") == 0) s_mode = MODE_FACE;
    else if (strcmp(mode, "clock") == 0) s_mode = MODE_CLOCK;
    else if (strcmp(mode, "weather") == 0) s_mode = MODE_WEATHER;
    s_dirty = true;
}

void display_tft_set_voice_state(const char *state)
{
    if (!state) return;
    s_speaking = (strcmp(state, "speaking") == 0);
    s_listening = (strcmp(state, "listening") == 0);
    if (strcmp(state, "sleep") == 0) s_sleeping = true;
    s_dirty = true;
}

void display_tft_set_sleeping(bool sleeping)
{
    s_sleeping = sleeping;
    if (sleeping) {
        s_speaking = false;
        s_listening = false;
    }
    s_dirty = true;
}

void display_tft_set_weather(float temp_c, const char *desc, float wind_kmh)
{
    s_weather_temp = temp_c;
    s_weather_wind = wind_kmh;
    if (desc) {
        strncpy(s_weather_desc, desc, sizeof(s_weather_desc) - 1);
    }
    if (s_mode == MODE_WEATHER) s_dirty = true;
}

void display_tft_tick(void)
{
    int64_t now = esp_timer_get_time() / 1000;
    if ((now - s_last_anim_ms) >= (s_speaking ? 140 : 450)) {
        s_last_anim_ms = now;
        s_anim_phase++;
        s_dirty = true;
    }
    if (s_dirty) {
        render_frame();
    }
}

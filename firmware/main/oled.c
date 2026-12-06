#include "oled.h"

#include <stdio.h>
#include <string.h>

#include "board_i2c.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "pins.h"

static const char *TAG = "oled";
static i2c_master_dev_handle_t s_dev;
static bool s_ok;
static bool s_dirty = true;
static char s_emotion[16] = "happy";
static char s_clock[8] = "--:--";
static char s_mode[16] = "face";
static char s_weather[32] = "";
static uint8_t s_fb[128 * 64 / 8];

/* Idle life: blink + bob + mouth */
static int64_t s_next_blink_us;
static int64_t s_blink_until_us;
static bool s_blinking;
static int s_bob; /* -1,0,1 vertical offset */
static int s_mouth; /* 0=closed .. 3=open */
static int64_t s_next_mouth_us;
static bool s_talking; /* stronger mouth when voice session */
static int s_zzz_phase; /* 0..5 floating Zzz when sleepy */

static esp_err_t oled_cmd(uint8_t cmd)
{
    uint8_t buf[2] = {0x00, cmd};
    return board_i2c_write(s_dev, buf, 2);
}

static void fb_clear(void)
{
    memset(s_fb, 0, sizeof(s_fb));
}

static void fb_pixel(int x, int y, bool on)
{
    if (x < 0 || x >= 128 || y < 0 || y >= 64) {
        return;
    }
    int i = x + (y / 8) * 128;
    if (on) {
        s_fb[i] |= (1 << (y & 7));
    } else {
        s_fb[i] &= ~(1 << (y & 7));
    }
}

static void fb_fill_rect(int x, int y, int w, int h, bool on)
{
    for (int yy = y; yy < y + h; yy++) {
        for (int xx = x; xx < x + w; xx++) {
            fb_pixel(xx, yy, on);
        }
    }
}

static void fb_circle(int cx, int cy, int r, bool fill)
{
    for (int y = -r; y <= r; y++) {
        for (int x = -r; x <= r; x++) {
            int d = x * x + y * y;
            if (fill) {
                if (d <= r * r) {
                    fb_pixel(cx + x, cy + y, true);
                }
            } else if (d >= (r - 1) * (r - 1) && d <= r * r) {
                fb_pixel(cx + x, cy + y, true);
            }
        }
    }
}

static void fb_hline(int x, int y, int w)
{
    for (int i = 0; i < w; i++) {
        fb_pixel(x + i, y, true);
    }
}

static const uint8_t FONT5x7[][5] = {
    {0x3E, 0x51, 0x49, 0x45, 0x3E}, {0x00, 0x42, 0x7F, 0x40, 0x00}, {0x42, 0x61, 0x51, 0x49, 0x46},
    {0x21, 0x41, 0x45, 0x4B, 0x31}, {0x18, 0x14, 0x12, 0x7F, 0x10}, {0x27, 0x45, 0x45, 0x45, 0x39},
    {0x3C, 0x4A, 0x49, 0x49, 0x30}, {0x01, 0x71, 0x09, 0x05, 0x03}, {0x36, 0x49, 0x49, 0x49, 0x36},
    {0x06, 0x49, 0x49, 0x29, 0x1E}, {0x00, 0x36, 0x36, 0x00, 0x00},
};

/* Z 5x7 */
static const uint8_t FONT_Z[5] = {0x61, 0x51, 0x49, 0x45, 0x43};

static void fb_draw_bits(int x, int y, const uint8_t *cols, int scale)
{
    for (int col = 0; col < 5; col++) {
        uint8_t bits = cols[col];
        for (int row = 0; row < 7; row++) {
            if (bits & (1 << row)) {
                fb_fill_rect(x + col * scale, y + row * scale, scale, scale, true);
            }
        }
    }
}

static void fb_glyph(int x, int y, char c, int scale)
{
    int idx = -1;
    if (c >= '0' && c <= '9') {
        idx = c - '0';
    } else if (c == ':') {
        idx = 10;
    } else if (c == 'Z' || c == 'z') {
        fb_draw_bits(x, y, FONT_Z, scale);
        return;
    }
    if (idx < 0) {
        return;
    }
    fb_draw_bits(x, y, FONT5x7[idx], scale);
}

static void fb_text(int x, int y, const char *s, int scale)
{
    while (*s) {
        fb_glyph(x, y, *s, scale);
        x += 6 * scale;
        s++;
    }
}

static void draw_zzz(int phase)
{
    /* three Z rising diagonally: phase 0..5 */
    int base_x = 96;
    int base_y = 36 - phase;
    if (phase >= 0) {
        fb_glyph(base_x, base_y + 10, 'Z', 1);
    }
    if (phase >= 2) {
        fb_glyph(base_x + 8, base_y + 2, 'Z', 1);
    }
    if (phase >= 4) {
        fb_glyph(base_x + 14, base_y - 6, 'Z', 2);
    }
}

static void draw_snore_mouth(int y, int open)
{
    /* snore: soft oval opens/closes */
    if (open <= 0) {
        fb_hline(56, y, 16);
    } else if (open == 1) {
        fb_fill_rect(58, y - 1, 12, 3, true);
        fb_fill_rect(60, y, 8, 1, false);
    } else {
        fb_fill_rect(56, y - 2, 16, 6, true);
        fb_fill_rect(59, y - 1, 10, 3, false);
    }
}

static void draw_open_eye(int cx, int cy, int r)
{
    fb_circle(cx, cy, r, true);
    /* highlight */
    fb_fill_rect(cx - r / 2, cy - r / 2, 3, 3, false);
}

static void draw_closed_eye(int cx, int cy, int w)
{
    fb_hline(cx - w / 2, cy, w);
    fb_hline(cx - w / 2 + 1, cy + 1, w - 2);
}

static void draw_mouth_happy(int y, int open)
{
    /* open 0=smile line, 1=soft arc, 2=oval, 3=wide talk */
    if (open <= 0) {
        fb_hline(50, y, 28);
        fb_pixel(49, y - 1, true);
        fb_pixel(78, y - 1, true);
    } else if (open == 1) {
        fb_hline(52, y, 24);
        fb_hline(54, y + 1, 20);
        fb_pixel(51, y - 1, true);
        fb_pixel(76, y - 1, true);
    } else if (open == 2) {
        fb_fill_rect(56, y - 1, 16, 5, true);
        fb_fill_rect(58, y, 12, 3, false);
    } else {
        fb_fill_rect(54, y - 2, 20, 8, true);
        fb_fill_rect(57, y - 1, 14, 5, false);
    }
}

static void draw_mouth_sad(int y, int open)
{
    if (open <= 0) {
        fb_hline(52, y, 24);
        fb_pixel(51, y + 1, true);
        fb_pixel(76, y + 1, true);
    } else {
        fb_hline(54, y, 20);
        fb_hline(56, y + 1, 16);
        fb_fill_rect(60, y + 1, 8, open, true);
    }
}

static void draw_mouth_for_emotion(const char *e, int y, int open)
{
    if (strcmp(e, "sad") == 0) {
        draw_mouth_sad(y, open);
    } else if (strcmp(e, "angry") == 0) {
        if (open <= 0) {
            fb_hline(50, y, 28);
        } else {
            fb_fill_rect(56, y - 1, 16, 2 + open, true);
            fb_fill_rect(58, y, 12, open, false);
        }
    } else if (strcmp(e, "surprised") == 0 || strcmp(e, "dizzy") == 0) {
        int rr = 4 + open;
        fb_circle(64, y, rr, open >= 2);
        if (open >= 2) {
            fb_circle(64, y, rr - 2, false);
        }
    } else if (strcmp(e, "suspicious") == 0) {
        fb_hline(58, y, 12 + open * 2);
        if (open > 0) {
            fb_fill_rect(60, y, 8, open, true);
        }
    } else if (strcmp(e, "sleepy") == 0) {
        fb_hline(54, y, 20);
    } else {
        /* happy / love / default */
        draw_mouth_happy(y, open);
    }
}

static bool emotion_can_blink(const char *e)
{
    return strcmp(e, "sleepy") != 0 && strcmp(e, "dizzy") != 0;
}

static void draw_emotion_face(const char *e, bool blink)
{
    const int lx = 40, rx = 88;
    const int ey = 28 + s_bob;
    const int r = 14;
    const int mouth_y = 50 + s_bob;
    const int mouth = s_mouth;

    if (strcmp(e, "sleepy") == 0) {
        /* heavy lids + snore mouth + floating Zzz */
        draw_closed_eye(lx, ey + 1, 22);
        draw_closed_eye(rx, ey + 1, 22);
        fb_hline(lx - 9, ey + 3, 18);
        fb_hline(rx - 9, ey + 3, 18);
        /* cheek puffs a bit when snoring open */
        if (mouth >= 2) {
            fb_circle(lx - 10, mouth_y - 2, 3, true);
            fb_circle(rx + 10, mouth_y - 2, 3, true);
        }
        draw_snore_mouth(mouth_y, mouth > 2 ? 2 : mouth);
        draw_zzz(s_zzz_phase);
        return;
    }

    if (blink && emotion_can_blink(e)) {
        draw_closed_eye(lx, ey, 22);
        draw_closed_eye(rx, ey, 22);
        draw_mouth_for_emotion(e, mouth_y, mouth);
        return;
    }

    if (strcmp(e, "happy") == 0) {
        draw_open_eye(lx, ey, r);
        draw_open_eye(rx, ey, r);
        fb_fill_rect(lx - 6, ey + 4, 12, 3, false);
        fb_fill_rect(rx - 6, ey + 4, 12, 3, false);
        draw_mouth_for_emotion(e, mouth_y, mouth);
    } else if (strcmp(e, "sad") == 0) {
        draw_open_eye(lx, ey, r);
        draw_open_eye(rx, ey, r);
        fb_fill_rect(lx - 5, ey + 2, 10, 6, false);
        fb_fill_rect(rx - 5, ey + 2, 10, 6, false);
        draw_mouth_for_emotion(e, mouth_y, mouth);
    } else if (strcmp(e, "surprised") == 0) {
        fb_circle(lx, ey, 16, true);
        fb_circle(rx, ey, 16, true);
        fb_circle(lx, ey, 5, false);
        fb_circle(rx, ey, 5, false);
        draw_mouth_for_emotion(e, mouth_y, mouth >= 1 ? mouth : 2);
    } else if (strcmp(e, "angry") == 0) {
        draw_open_eye(lx, ey, r);
        draw_open_eye(rx, ey, r);
        fb_hline(lx - 12, ey - 10, 20);
        fb_hline(rx - 8, ey - 10, 20);
        fb_fill_rect(lx - 4, ey - 4, 8, 8, false);
        fb_fill_rect(rx - 4, ey - 4, 8, 8, false);
        draw_mouth_for_emotion(e, mouth_y, mouth);
    } else if (strcmp(e, "love") == 0) {
        fb_fill_rect(lx - 8, ey - 4, 7, 7, true);
        fb_fill_rect(lx + 1, ey - 4, 7, 7, true);
        fb_fill_rect(lx - 6, ey + 2, 12, 8, true);
        fb_fill_rect(rx - 8, ey - 4, 7, 7, true);
        fb_fill_rect(rx + 1, ey - 4, 7, 7, true);
        fb_fill_rect(rx - 6, ey + 2, 12, 8, true);
        draw_mouth_for_emotion(e, mouth_y, mouth);
    } else if (strcmp(e, "suspicious") == 0) {
        fb_fill_rect(lx - 12, ey - 4, 24, 8, true);
        fb_fill_rect(rx - 12, ey - 4, 24, 8, true);
        fb_fill_rect(lx - 4, ey - 2, 6, 4, false);
        fb_fill_rect(rx + 2, ey - 2, 6, 4, false);
        draw_mouth_for_emotion(e, mouth_y, mouth);
    } else { /* dizzy */
        fb_circle(lx, ey, r, false);
        fb_circle(rx, ey, r, false);
        fb_circle(lx, ey, 4, true);
        fb_circle(rx, ey, 4, true);
        fb_hline(lx - 6, ey - 10, 12);
        fb_hline(rx - 6, ey - 10, 12);
        draw_mouth_for_emotion(e, mouth_y, mouth);
    }
}

static void draw_clock_big(void)
{
    int len = (int)strlen(s_clock);
    int scale = 3;
    int w = len * 6 * scale;
    int x = (128 - w) / 2;
    fb_text(x < 0 ? 0 : x, 22, s_clock, scale);
}

static void draw_weather(void)
{
    fb_text(8, 8, s_clock, 2);
    if (s_weather[0]) {
        int n = (int)strlen(s_weather);
        if (n > 20) {
            n = 20;
        }
        for (int i = 0; i < n; i++) {
            fb_fill_rect(8 + i * 6, 40, 4, (s_weather[i] % 7) + 4, true);
        }
        fb_text(8, 52, "--C", 2);
    }
}

static esp_err_t oled_flush(void)
{
    if (!s_ok) {
        return ESP_ERR_INVALID_STATE;
    }
    for (int page = 0; page < 8; page++) {
        oled_cmd(0xB0 + page);
        oled_cmd(0x00);
        oled_cmd(0x10);
        uint8_t buf[129];
        buf[0] = 0x40;
        memcpy(buf + 1, &s_fb[page * 128], 128);
        esp_err_t err = board_i2c_write(s_dev, buf, sizeof(buf));
        if (err != ESP_OK) {
            return err;
        }
    }
    return ESP_OK;
}

static void oled_render(void)
{
    fb_clear();
    if (strcmp(s_mode, "clock") == 0) {
        draw_clock_big();
    } else if (strcmp(s_mode, "weather") == 0) {
        draw_weather();
    } else {
        draw_emotion_face(s_emotion, s_blinking);
        fb_text(2, 0, s_clock, 1);
    }
    oled_flush();
    s_dirty = false;
}

static void schedule_next_blink(int64_t now)
{
    /* 2.2s .. 5.5s between blinks */
    int span = 2200 + (int)((now / 1000) % 3300);
    s_next_blink_us = now + (int64_t)span * 1000;
}

void oled_init(void)
{
    if (board_i2c_init() != ESP_OK) {
        ESP_LOGW(TAG, "I2C missing — OLED disabled");
        return;
    }
    if (board_i2c_add_device(OLED_I2C_ADDR, &s_dev) != ESP_OK) {
        ESP_LOGW(TAG, "add device failed");
        return;
    }

    const uint8_t init[] = {
        0xAE, 0xD5, 0x80, 0xA8, 0x3F, 0xD3, 0x00, 0x40, 0x8D, 0x14, 0x20, 0x00,
        0xA1, 0xC8, 0xDA, 0x12, 0x81, 0xCF, 0xD9, 0xF1, 0xDB, 0x40, 0xA4, 0xA6, 0xAF,
    };
    for (size_t i = 0; i < sizeof(init); i++) {
        if (oled_cmd(init[i]) != ESP_OK) {
            ESP_LOGW(TAG, "SSD1306 not found @0x%02X — continuing without display", OLED_I2C_ADDR);
            return;
        }
    }
    s_ok = true;
    s_blinking = false;
    s_mouth = 0;
    s_talking = false;
    int64_t now = esp_timer_get_time();
    schedule_next_blink(now);
    s_next_mouth_us = now + 400000;
    ESP_LOGI(TAG, "SSD1306 OK @0x%02X (blink+mouth idle on)", OLED_I2C_ADDR);
    s_dirty = true;
    oled_render();
}

void oled_set_emotion(const char *emotion)
{
    if (!emotion) {
        return;
    }
    snprintf(s_emotion, sizeof(s_emotion), "%s", emotion);
    s_blinking = false;
    if (strcmp(s_mode, "face") == 0) {
        s_dirty = true;
    }
    ESP_LOGI(TAG, "emotion -> %s", s_emotion);
}

void oled_set_clock(const char *hhmm)
{
    if (!hhmm) {
        return;
    }
    snprintf(s_clock, sizeof(s_clock), "%s", hhmm);
    s_dirty = true;
}

void oled_set_display_mode(const char *mode)
{
    if (!mode) {
        return;
    }
    if (strcmp(mode, "clock") && strcmp(mode, "weather") && strcmp(mode, "face")) {
        return;
    }
    snprintf(s_mode, sizeof(s_mode), "%s", mode);
    s_dirty = true;
    ESP_LOGI(TAG, "mode -> %s", s_mode);
}

void oled_set_weather_line(const char *line)
{
    if (!line) {
        return;
    }
    snprintf(s_weather, sizeof(s_weather), "%s", line);
    if (strcmp(s_mode, "weather") == 0) {
        s_dirty = true;
    }
}

void oled_set_talking(bool on)
{
    s_talking = on;
    if (!on) {
        s_mouth = 0;
        s_dirty = true;
    }
}

void oled_tick(void)
{
    if (!s_ok) {
        return;
    }

    if (strcmp(s_mode, "face") == 0) {
        int64_t now = esp_timer_get_time();

        bool sleepy = strcmp(s_emotion, "sleepy") == 0;

        /* bob: slower when awake, snore-heave when sleepy */
        static int64_t next_bob;
        if (now >= next_bob) {
            s_bob = (s_bob == 0) ? 1 : (s_bob == 1 ? -1 : 0);
            next_bob = now + (sleepy ? 700000 : 1200000);
            s_dirty = true;
        }

        /* mouth + Zzz */
        if (now >= s_next_mouth_us) {
            if (sleepy) {
                /* snore cycle 0→1→2→1→0 + rising Zzz */
                static int snore_dir = 1;
                s_mouth += snore_dir;
                if (s_mouth >= 2) {
                    s_mouth = 2;
                    snore_dir = -1;
                } else if (s_mouth <= 0) {
                    s_mouth = 0;
                    snore_dir = 1;
                }
                s_zzz_phase = (s_zzz_phase + 1) % 6;
                s_next_mouth_us = now + 350000;
            } else if (s_talking) {
                s_mouth = (s_mouth % 3) + 1;
                s_next_mouth_us = now + 120000;
            } else {
                static int dir = 1;
                s_mouth += dir;
                if (s_mouth >= 2) {
                    s_mouth = 2;
                    dir = -1;
                } else if (s_mouth <= 0) {
                    s_mouth = 0;
                    dir = 1;
                }
                s_next_mouth_us = now + 280000;
            }
            s_dirty = true;
        }

        if (emotion_can_blink(s_emotion)) {
            if (!s_blinking && now >= s_next_blink_us) {
                s_blinking = true;
                s_blink_until_us = now + 140000;
                s_dirty = true;
            } else if (s_blinking && now >= s_blink_until_us) {
                s_blinking = false;
                schedule_next_blink(now);
                if ((now / 1000) % 5 == 0) {
                    s_next_blink_us = now + 280000;
                }
                s_dirty = true;
            }
        }
    }

    if (s_dirty) {
        oled_render();
    }
}

const char *oled_get_emotion(void)
{
    return s_emotion;
}

const char *oled_get_display_mode(void)
{
    return s_mode;
}

bool oled_ok(void)
{
    return s_ok;
}

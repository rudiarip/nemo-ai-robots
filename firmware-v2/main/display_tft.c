#include "display_tft.h"

#include <ctype.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "driver/spi_master.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "pins_v2.h"

static const char *TAG = "tft_v2";
static esp_lcd_panel_handle_t s_panel = NULL;

/* Double strip buffer (2 x 240 x 20 px RGB565 = 19.2 KB) — ping-pong DMA agar lebih mulus */
#define STRIP_H 20
static uint16_t s_strip[2][TFT_WIDTH * STRIP_H];

/* Rotasi layar: 0, 90, 180, atau 270 derajat (ubah sesuai arah pin header casing horizontal) */
#define TFT_ROTATION_DEG 0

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

typedef enum {
    WEATHER_SUNNY = 0,
    WEATHER_CLOUDY,
    WEATHER_RAINY,
} weather_kind_t;

typedef struct {
    uint8_t r, g, b;
} rgb_t;

static nemo_emo_t s_emo = EMO_HAPPY;
static nemo_mode_t s_mode = MODE_FACE;
static bool s_sleeping = false;
static bool s_speaking = false;
static bool s_listening = false;
static bool s_thinking = false;
static bool s_wifi_online = false;
static bool s_setup_mode = false;
static bool s_dirty = true;
static float s_weather_temp = 0.0f;
static float s_weather_wind = 0.0f;
static char s_weather_desc[32] = "";
static bool s_weather_valid = false;
static weather_kind_t s_weather_kind = WEATHER_SUNNY;

static int64_t s_last_frame_ms = 0;
static float s_time_s = 0.0f;

/* Gaze & natural blink */
static float s_gaze_x = 0.0f, s_gaze_y = 0.0f;
static float s_gaze_tx = 0.0f, s_gaze_ty = 0.0f;
static int64_t s_next_gaze_ms = 0;
static float s_blink = 0.0f;
static int64_t s_blink_start_ms = 0;
static int64_t s_next_blink_ms = 2400;

/* Precomputed per-frame state */
static struct {
    int lx, ly, rx, ry;
    int gx, gy;
    int bob;
    int shiver_x;
    int pulse;         /* 0..100 */
    int float_y;       /* 0..32 */
    int drop_y;        /* 0..48 */
    int mouth_open;    /* 0..16 */
    int think_x[3], think_y[3];
    int sec;
    bool synced;
    bool colon_on;
    char clock_time[16];
    char clock_date[20];
    char weather_temp[16];
    char weather_wind[24];
    char weather_desc_up[24];
} f;

/* --- Color helpers (cute pastel palette) --- */
static inline uint16_t pack_rgb(uint8_t r, uint8_t g, uint8_t b)
{
    uint16_t v = ((uint16_t)(r & 0xF8) << 8) | ((uint16_t)(g & 0xFC) << 3) | (b >> 3);
    return (uint16_t)((v >> 8) | (v << 8));
}

static inline uint16_t pack_c(rgb_t c)
{
    return pack_rgb(c.r, c.g, c.b);
}

static inline rgb_t lerp_c(rgb_t a, rgb_t b, int t256)
{
    if (t256 <= 0) return a;
    if (t256 >= 256) return b;
    return (rgb_t){
        (uint8_t)(a.r + (((int)b.r - (int)a.r) * t256 >> 8)),
        (uint8_t)(a.g + (((int)b.g - (int)a.g) * t256 >> 8)),
        (uint8_t)(a.b + (((int)b.b - (int)a.b) * t256 >> 8)),
    };
}

static inline rgb_t add_c(rgb_t a, rgb_t b, int s256)
{
    int r = a.r + ((b.r * s256) >> 8);
    int g = a.g + ((b.g * s256) >> 8);
    int bl = a.b + ((b.b * s256) >> 8);
    return (rgb_t){
        (uint8_t)(r > 255 ? 255 : r),
        (uint8_t)(g > 255 ? 255 : g),
        (uint8_t)(bl > 255 ? 255 : bl),
    };
}

/* --- Parsing --- */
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

static weather_kind_t classify_weather(const char *desc)
{
    if (!desc || !*desc) return WEATHER_SUNNY;
    char low[32];
    size_t i = 0;
    for (; desc[i] && i < sizeof(low) - 1; i++) low[i] = (char)tolower((unsigned char)desc[i]);
    low[i] = '\0';
    if (strstr(low, "hujan") || strstr(low, "gerimis") || strstr(low, "petir") ||
        strstr(low, "badai") || strstr(low, "rain") || strstr(low, "drizzle") || strstr(low, "storm")) {
        return WEATHER_RAINY;
    }
    if (strstr(low, "awan") || strstr(low, "mendung") || strstr(low, "kabut") ||
        strstr(low, "cloud") || strstr(low, "overcast") || strstr(low, "fog")) {
        return WEATHER_CLOUDY;
    }
    return WEATHER_SUNNY;
}

/* --- Fast geometry helpers --- */
static inline int isqrt_fast(int v)
{
    if (v <= 0) return 0;
    int r = 0, bit = 1 << 14;
    while (bit > v) bit >>= 2;
    while (bit != 0) {
        if (v >= r + bit) { v -= r + bit; r = (r >> 1) + bit; }
        else { r >>= 1; }
        bit >>= 2;
    }
    return r;
}

static inline bool in_round_rect(int x, int y, int cx, int cy, int hw, int hh, int r)
{
    if (hw <= 0 || hh <= 0) return false;
    if (r > hw) r = hw;
    if (r > hh) r = hh;
    int dx = abs(x - cx) - (hw - r);
    int dy = abs(y - cy) - (hh - r);
    if (dx <= 0 && dy <= 0) return true;
    if (dx < 0) dx = 0;
    if (dy < 0) dy = 0;
    return (dx * dx + dy * dy) <= (r * r);
}

static inline bool in_ellipse(int x, int y, int cx, int cy, int rx, int ry)
{
    if (rx <= 0 || ry <= 0) return false;
    int dx = x - cx, dy = y - cy;
    /* Integer cross-multiply avoids float */
    return (dx * dx * ry * ry + dy * dy * rx * rx) <= (rx * rx * ry * ry);
}

static bool in_cute_heart(int x, int y, int cx, int cy, int sz)
{
    int dx = x - cx;
    int dy = -(y - cy) + sz / 6;
    if (abs(dx) > sz * 3 / 2 || abs(dy) > sz * 3 / 2) return false;
    float nx = (float)dx / (float)sz;
    float ny = (float)dy / (float)sz;
    float a = nx * nx + ny * ny - 1.0f;
    return (a * a * a - nx * nx * ny * ny * ny) <= 0.0f;
}

static inline bool in_star4(int x, int y, int cx, int cy, int r)
{
    int dx = abs(x - cx), dy = abs(y - cy);
    if (dx > r || dy > r) return false;
    return (dx + dy <= r * 2 / 3 && (dx <= r / 3 || dy <= r / 3)) || (dx <= 2 && dy <= r) || (dy <= 2 && dx <= r);
}

static inline bool in_music_note(int x, int y, int cx, int cy)
{
    bool head = in_ellipse(x, y, cx - 3, cy + 8, 5, 4);
    bool stem = (x >= cx + 1 && x <= cx + 3 && y >= cy - 10 && y <= cy + 8);
    bool flag = (x >= cx + 2 && x <= cx + 10 && y >= cy - 10 && y <= cy - 4 && (y - (cy - 10)) <= (x - (cx + 2)) + 2);
    return head || stem || flag;
}

static inline bool in_sweat_drop(int x, int y, int cx, int cy, int r)
{
    if (in_ellipse(x, y, cx, cy + r / 2, r, r + 2)) return true;
    int dy = y - (cy - r - 4);
    if (dy >= 0 && dy <= (r * 3) / 2 + 4) {
        int half_w = (dy * r) / ((r * 3) / 2 + 4);
        if (abs(x - cx) <= half_w) return true;
    }
    return false;
}

static inline bool in_snowflake(int x, int y, int cx, int cy, int r)
{
    int dx = abs(x - cx), dy = abs(y - cy);
    if (dx > r || dy > r) return false;
    if (dx <= 1 || dy <= 1) return true;
    int diag = abs(dx - dy);
    if (diag <= 1 && (dx + dy) <= (r * 3) / 2) return true;
    return false;
}

/* Cute rounded bubbly 5x7 font (renders smooth circles instead of sharp blocks for larger scales) */
static const uint8_t *glyph_5x7(char c)
{
    static const uint8_t g_sp[5]    = {0x00,0x00,0x00,0x00,0x00};
    static const uint8_t g_dot[5]   = {0x00,0x60,0x60,0x00,0x00};
    static const uint8_t g_dash[5]  = {0x08,0x08,0x08,0x08,0x08};
    static const uint8_t g_slash[5] = {0x20,0x10,0x08,0x04,0x02};
    static const uint8_t g_colon[5] = {0x00,0x36,0x36,0x00,0x00};
    static const uint8_t g_deg[5]   = {0x00,0x06,0x09,0x06,0x00};
    static const uint8_t g_dig[10][5] = {
        {0x3E,0x41,0x41,0x41,0x3E}, {0x00,0x42,0x7F,0x40,0x00},
        {0x62,0x51,0x49,0x49,0x46}, {0x22,0x41,0x49,0x49,0x36},
        {0x18,0x14,0x12,0x7F,0x10}, {0x2F,0x49,0x49,0x49,0x31},
        {0x3E,0x49,0x49,0x49,0x32}, {0x01,0x71,0x09,0x05,0x03},
        {0x36,0x49,0x49,0x49,0x36}, {0x26,0x49,0x49,0x49,0x3E},
    };
    static const uint8_t g_alpha[26][5] = {
        {0x7E,0x11,0x11,0x11,0x7E}, {0x7F,0x49,0x49,0x49,0x36},
        {0x3E,0x41,0x41,0x41,0x22}, {0x7F,0x41,0x41,0x22,0x1C},
        {0x7F,0x49,0x49,0x49,0x41}, {0x7F,0x09,0x09,0x09,0x01},
        {0x3E,0x41,0x49,0x49,0x7A}, {0x7F,0x08,0x08,0x08,0x7F},
        {0x00,0x41,0x7F,0x41,0x00}, {0x20,0x40,0x41,0x3F,0x01},
        {0x7F,0x08,0x14,0x22,0x41}, {0x7F,0x40,0x40,0x40,0x40},
        {0x7F,0x02,0x0C,0x02,0x7F}, {0x7F,0x04,0x08,0x10,0x7F},
        {0x3E,0x41,0x41,0x41,0x3E}, {0x7F,0x09,0x09,0x09,0x06},
        {0x3E,0x41,0x51,0x21,0x5E}, {0x7F,0x09,0x19,0x29,0x46},
        {0x46,0x49,0x49,0x49,0x31}, {0x01,0x01,0x7F,0x01,0x01},
        {0x3F,0x40,0x40,0x40,0x3F}, {0x1F,0x20,0x40,0x20,0x1F},
        {0x3F,0x40,0x38,0x40,0x3F}, {0x63,0x14,0x08,0x14,0x63},
        {0x07,0x08,0x70,0x08,0x07}, {0x61,0x51,0x49,0x45,0x43},
    };
    if (c >= '0' && c <= '9') return g_dig[c - '0'];
    c = (char)toupper((unsigned char)c);
    if (c >= 'A' && c <= 'Z') return g_alpha[c - 'A'];
    if (c == '.') return g_dot;
    if (c == '-') return g_dash;
    if (c == '/') return g_slash;
    if (c == ':') return g_colon;
    if (c == '*') return g_deg;
    return g_sp;
}

static bool hit_text_bubbly(int px, int py, const char *txt, int cx, int cy, int scale)
{
    if (!txt || !*txt || scale <= 0) return false;
    int len = (int)strlen(txt);
    int adv = (scale >= 4) ? (6 * scale + 2) : (6 * scale);
    int total_w = len * adv - (adv - 5 * scale);
    int x0 = cx - total_w / 2;
    int y0 = cy - (7 * scale) / 2;
    if (py < y0 - 2 || py >= y0 + 7 * scale + 2) return false;
    if (px < x0 - 2 || px >= x0 + total_w + 2) return false;
    int rx = px - x0;
    if (rx < 0) rx = 0;
    int ch_idx = rx / adv;
    if (ch_idx < 0 || ch_idx >= len) return false;
    const uint8_t *g = glyph_5x7(txt[ch_idx]);
    int ox = x0 + ch_idx * adv;

    if (scale >= 4) {
        /* Smooth bubbly capsule dots for cute large numbers (jam & suhu) */
        int r = scale * 6 / 10;
        int col = (px - ox) / scale;
        int row = (py - y0) / scale;
        for (int dc = -1; dc <= 1; dc++) {
            int cc = col + dc;
            if (cc < 0 || cc >= 5) continue;
            uint8_t bits = g[cc];
            if (!bits) continue;
            for (int dr = -1; dr <= 1; dr++) {
                int rr = row + dr;
                if (rr < 0 || rr >= 7) continue;
                if (bits & (1 << rr)) {
                    int dcx = px - (ox + cc * scale + scale / 2);
                    int dcy = py - (y0 + rr * scale + scale / 2);
                    if (dcx * dcx + dcy * dcy <= r * r) return true;
                }
            }
        }
        return false;
    }

    int col_in = (px - ox) / scale;
    int row = (py - y0) / scale;
    if (col_in < 0 || col_in >= 5 || row < 0 || row >= 7) return false;
    return (g[col_in] & (1 << row)) != 0;
}

/* Soft blushing oval cheeks (kawaii signature!) */
static rgb_t apply_blush(rgb_t bg, int x, int y, int lx, int rx, int y_b, rgb_t col, int strength)
{
    int d1 = (x - lx) * (x - lx) + (y - y_b) * (y - y_b) * 3;
    int d2 = (x - rx) * (x - rx) + (y - y_b) * (y - y_b) * 3;
    int d = (d1 < d2) ? d1 : d2;
    if (d < 400) {
        int s = ((400 - d) * strength) / 400;
        return add_c(bg, col, s);
    }
    return bg;
}

/* --- Per-frame precomputation --- */
static void prepare_frame(int64_t now_ms)
{
    s_time_s = (float)now_ms * 0.001f;

    if (s_thinking) { s_gaze_tx = 5.0f; s_gaze_ty = -6.0f; }
    else if (s_listening) { s_gaze_tx = 0.0f; s_gaze_ty = -1.0f; }
    else if (s_emo == EMO_SHY) { s_gaze_tx = -4.0f; s_gaze_ty = 5.0f; }
    else if (s_emo == EMO_SUSPICIOUS) { s_gaze_tx = sinf(s_time_s * 1.2f) * 7.0f; s_gaze_ty = 0.0f; }
    else if (now_ms >= s_next_gaze_ms) {
        s_gaze_tx = (float)((int32_t)(esp_random() % 13) - 6);
        s_gaze_ty = (float)((int32_t)(esp_random() % 9) - 4);
        s_next_gaze_ms = now_ms + 1600 + (esp_random() % 2400);
    }
    s_gaze_x += (s_gaze_tx - s_gaze_x) * 0.25f;
    s_gaze_y += (s_gaze_ty - s_gaze_y) * 0.25f;
    f.gx = (int)s_gaze_x;
    f.gy = (int)s_gaze_y;

    /* Soft blinking */
    if (!s_sleeping && !s_speaking && s_emo != EMO_LAUGH && s_emo != EMO_LOVE) {
        if (now_ms >= s_next_blink_ms) {
            s_blink_start_ms = now_ms;
            s_next_blink_ms = now_ms + 2800 + (esp_random() % 3000);
        }
        int64_t bt = now_ms - s_blink_start_ms;
        s_blink = (bt >= 0 && bt < 180) ? sinf(((float)bt / 180.0f) * 3.14159f) : 0.0f;
    } else {
        s_blink = 0.0f;
    }

    f.bob = (int)(sinf(s_time_s * (s_speaking ? 6.8f : 2.2f)) * 3.0f);
    f.shiver_x = (s_emo == EMO_COLD || s_emo == EMO_SCARED) ? (int)(sinf(s_time_s * 38.0f) * 2.0f) : 0;
    f.pulse = (int)((sinf(s_time_s * 4.2f) * 0.5f + 0.5f) * 100.0f);
    f.float_y = (int)(fmodf(s_time_s * 22.0f, 32.0f));
    f.drop_y = (int)(fmodf(s_time_s * 46.0f, 48.0f));
    f.mouth_open = 5 + (int)((sinf(s_time_s * 14.0f) * 0.5f + 0.5f) * 9.0f);

    f.lx = 70 + f.gx + f.shiver_x;
    f.rx = 170 + f.gx + f.shiver_x;
    f.ly = 108 + f.gy + f.bob;
    f.ry = 108 + f.gy + f.bob;

    for (int i = 0; i < 3; i++) {
        float ang = s_time_s * 3.6f + (float)i * 2.09439f;
        f.think_x[i] = 120 + (int)(cosf(ang) * 24.0f);
        f.think_y[i] = 176 + (int)(sinf(ang) * 6.0f);
    }

    /* Indonesian real clock via SNTP (WIB-7) */
    time_t now = time(NULL);
    struct tm tinfo;
    localtime_r(&now, &tinfo);
    f.colon_on = ((now_ms / 500) % 2) == 0;
    static const char *hari[7] = {"MIN", "SEN", "SEL", "RAB", "KAM", "JUM", "SAB"};
    static const char *bln[12] = {"JAN", "FEB", "MAR", "APR", "MEI", "JUN", "JUL", "AGU", "SEP", "OKT", "NOV", "DES"};

    if (tinfo.tm_year >= (2024 - 1900)) {
        f.synced = true;
        snprintf(f.clock_time, sizeof(f.clock_time), f.colon_on ? "%02d:%02d" : "%02d %02d", tinfo.tm_hour, tinfo.tm_min);
        snprintf(f.clock_date, sizeof(f.clock_date), "%s %02d %s", hari[tinfo.tm_wday % 7], tinfo.tm_mday, bln[tinfo.tm_mon % 12]);
        f.sec = tinfo.tm_sec;
    } else {
        f.synced = false;
        int64_t up_s = now_ms / 1000;
        snprintf(f.clock_time, sizeof(f.clock_time), f.colon_on ? "%02d:%02d" : "%02d %02d",
                 (int)((up_s / 60) % 100), (int)(up_s % 60));
        snprintf(f.clock_date, sizeof(f.clock_date), "NEMO V2");
        f.sec = (int)(up_s % 60);
    }

    snprintf(f.weather_temp, sizeof(f.weather_temp), "%.0f*C", s_weather_temp);
    snprintf(f.weather_wind, sizeof(f.weather_wind), "ANGIN %.0f KM/H", s_weather_wind);
    size_t j = 0;
    const char *src = s_weather_desc[0] ? s_weather_desc : "CERAH";
    for (; src[j] && j < 18; j++) f.weather_desc_up[j] = (char)toupper((unsigned char)src[j]);
    f.weather_desc_up[j] = '\0';
}

/* Cute big round kawaii eye helper */
static bool draw_kawaii_eye(int x, int y, int cx, int cy, int r, rgb_t ring, rgb_t dark, rgb_t *out)
{
    int dx = x - cx, dy = y - cy;
    int d2 = dx * dx + dy * dy;
    if (d2 > r * r) return false;
    /* Outer soft pastel sky-blue ring */
    int ir = r * 72 / 100;
    if (d2 > ir * ir) {
        *out = ring;
        return true;
    }
    /* Sparkles inside pupil */
    int sx1 = cx - r / 3 + f.gx / 3, sy1 = cy - r / 3 + f.gy / 3;
    int sx2 = cx + r / 3 + f.gx / 3, sy2 = cy + r / 3 + f.gy / 3;
    if ((x - sx1) * (x - sx1) + (y - sy1) * (y - sy1) <= (r / 4) * (r / 4)) {
        *out = (rgb_t){255, 255, 255};
        return true;
    }
    if ((x - sx2) * (x - sx2) + (y - sy2) * (y - sy2) <= (r / 7) * (r / 7)) {
        *out = (rgb_t){225, 248, 255};
        return true;
    }
    *out = dark;
    return true;
}

/* --- Helper: angled squircle/capsule LED robot eye (tanpa pupil, gaya Cozmo/Vector/Eilik) --- */
static bool in_tilted_squircle(int x, int y, int cx, int cy, int hw, int hh, int r, int tilt_num, int tilt_den)
{
    int dx = x - cx;
    int dy = y - cy;
    /* Subtle shear/tilt for cute angled robot eyes (ngambek / sedih) */
    int sy = dy - (dx * tilt_num) / tilt_den;
    return in_round_rect(cx + dx, cy + sy, cx, cy, hw, hh, r);
}

static int squircle_dist(int x, int y, int cx, int cy, int hw, int hh, int r)
{
    if (r > hw) r = hw;
    if (r > hh) r = hh;
    int dx = abs(x - cx) - (hw - r);
    int dy = abs(y - cy) - (hh - r);
    if (dx <= 0 && dy <= 0) return -1;
    if (dx < 0) dx = 0;
    if (dy < 0) dy = 0;
    return isqrt_fast(dx * dx + dy * dy) - r;
}

/* --- Robot Visor FACE renderer (gaya Cozmo / Vector / Eilik — ramah anak) --- */
static uint16_t shade_face_pixel(int x, int y)
{
    /* Matte dark-navy glass visor background */
    const rgb_t bg_top = {22, 30, 46};
    const rgb_t bg_bot = {14, 20, 32};
    rgb_t bg = lerp_c(bg_top, bg_bot, (y * 256) / TFT_HEIGHT);

    /* Subtle dark-glass diagonal highlight sheen */
    if (x + y < 220 && x + y > 180) {
        bg = add_c(bg, (rgb_t){255, 255, 255}, 6);
    }

    if (s_sleeping) {
        /* Cozy dimmed sleeping visor (persis konsep TIDUR!) */
        int breath = f.bob / 2;
        bg = lerp_c((rgb_t){18, 24, 42}, (rgb_t){24, 28, 52}, (y * 256) / TFT_HEIGHT);

        /* Subtle pastel crescent moon top-left */
        int dm = (x - 54) * (x - 54) + (y - 54) * (y - 54);
        int dcut = (x - 62) * (x - 62) + (y - 48) * (y - 48);
        if (dm <= 17 * 17 && dcut >= 13 * 13) return pack_rgb(168, 192, 224);

        /* Tiny twinkling stars */
        if (in_star4(x, y, 86, 36, 5 + (f.pulse / 35))) return pack_rgb(205, 220, 245);
        if (in_star4(x, y, 36, 78, 4 + ((100 - f.pulse) / 40))) return pack_rgb(175, 198, 232);

        /* Two horizontal smiling closed-eye visor bars ('︶ ︶') */
        int dlx = x - 72, drx = x - 168;
        if (abs(dlx) <= 26 && abs(y - (130 + breath - (dlx * dlx) / 85)) <= 5) {
            return pack_rgb(142, 168, 206);
        }
        if (abs(drx) <= 26 && abs(y - (130 + breath - (drx * drx) / 85)) <= 5) {
            return pack_rgb(142, 168, 206);
        }
        /* Gentle calm smile bar */
        int mx = x - 120;
        if (abs(mx) <= 18 && abs(y - (166 + breath - (mx * mx) / 42)) <= 4) {
            return pack_rgb(142, 168, 206);
        }
        /* Rising soft Zzz */
        int zy1 = 86 - f.float_y;
        int zy2 = 64 - ((f.float_y + 12) % 32);
        if (hit_text_bubbly(x, y, "Z", 174, zy1, 2)) return pack_rgb(160, 185, 222);
        if (hit_text_bubbly(x, y, "Z", 198, zy2, 3)) return pack_rgb(185, 208, 240);
        return pack_c(bg);
    }

    /* Blink animation: plump squircle squashes cleanly into a soft horizontal visor bar */
    if (s_blink > 0.55f) {
        if (in_round_rect(x, y, f.lx, f.ly, 30, 5, 5) ||
            in_round_rect(x, y, f.rx, f.ry, 30, 5, 5)) {
            return pack_rgb(130, 215, 255);
        }
        return pack_c(bg);
    }

    /* --- EMO_LOVE: Two plump pastel-pink glowing heart visor eyes --- */
    if (s_emo == EMO_LOVE) {
        bg = apply_blush(bg, x, y, 58, 182, 152 + f.bob, (rgb_t){255, 115, 160}, 190);
        int hsz = 26 + (f.pulse / 35);
        if (in_cute_heart(x, y, f.lx, f.ly + 2, hsz) ||
            in_cute_heart(x, y, f.rx, f.ry + 2, hsz)) {
            return pack_rgb(255, 128, 168);
        }
        if (in_cute_heart(x, y, 42, 66 - (f.float_y / 2), 6) ||
            in_cute_heart(x, y, 198, 52 - (f.float_y * 2 / 3), 8) ||
            in_cute_heart(x, y, 214, 78 - (f.float_y / 3), 5)) {
            return pack_rgb(255, 155, 190);
        }
        return pack_c(bg);
    }

    /* --- EMO_LAUGH: Thick rounded sunny-yellow '^ ^' visor arcs + sparkles --- */
    if (s_emo == EMO_LAUGH) {
        int dlx = x - f.lx, drx = x - f.rx;
        if (abs(dlx) <= 28 && abs(y - (f.ly + 10 + (dlx * dlx) / 30)) <= 7) {
            return pack_rgb(255, 214, 78);
        }
        if (abs(drx) <= 28 && abs(y - (f.ry + 10 + (drx * drx) / 30)) <= 7) {
            return pack_rgb(255, 214, 78);
        }
        if (in_star4(x, y, 192, 54, 11 + (f.pulse / 30)) ||
            in_star4(x, y, 46, 156, 9 + ((100 - f.pulse) / 35))) {
            return pack_rgb(255, 228, 105);
        }
        return pack_c(bg);
    }

    /* --- EMO_ANGRY (NGAMBEK): Cute tilted coral-orange squircle eyes + puffy cheeks --- */
    if (s_emo == EMO_ANGRY) {
        bg = apply_blush(bg, x, y, 56, 184, 156 + f.bob, (rgb_t){255, 115, 78}, 215);
        bool el = in_tilted_squircle(x, y, f.lx + 2, f.ly + 4, 28, 22, 10, 1, 3);
        bool er = in_tilted_squircle(x, y, f.rx - 2, f.ry + 4, 28, 22, 10, -1, 3);
        if (el || er) {
            return pack_rgb(255, 122, 78);
        }
        return pack_c(bg);
    }

    /* --- EMO_SAD (SEDIH): Drooping blue squircle eyes + tiny glowing teardrop --- */
    if (s_emo == EMO_SAD) {
        bool el = in_tilted_squircle(x, y, f.lx, f.ly + 4, 29, 24, 12, -1, 3);
        bool er = in_tilted_squircle(x, y, f.rx, f.ry + 4, 29, 24, 12, 1, 3);
        if (el || er) {
            return pack_rgb(90, 175, 255);
        }
        /* Cute rounded teardrop falling smoothly below left eye */
        int tx = f.lx - 18;
        int ty = 152 + (f.drop_y / 2);
        if (in_ellipse(x, y, tx, ty + 4, 6, 8) || (abs(x - tx) <= 4 && y >= ty - 5 && y <= ty + 2 && abs(x - tx) <= (y - (ty - 5)) * 2 / 3 + 1)) {
            return pack_rgb(125, 228, 255);
        }
        return pack_c(bg);
    }

    /* --- EMO_COOL: Sleek glowing emerald-teal visor sunglasses --- */
    if (s_emo == EMO_COOL) {
        bool bar = (y >= f.ly - 10 && y <= f.ly - 2 && x >= 22 && x <= 218);
        bool sl = in_round_rect(x, y, 70, f.ly + 6, 44, 24, 12);
        bool sr = in_round_rect(x, y, 170, f.ry + 6, 44, 24, 12);
        if (bar || sl || sr) {
            int sx = (int)(fmodf(s_time_s * 95.0f, 320.0f)) - 50;
            if ((sl || sr) && abs((x - sx) + (y - f.ly)) < 7) return pack_rgb(220, 255, 245);
            return pack_rgb(80, 230, 185);
        }
        return pack_c(bg);
    }

    /* --- EMO_DIZZY: Rotating pastel-purple spiral visor eyes --- */
    if (s_emo == EMO_DIZZY) {
        int rl = isqrt_fast((x - f.lx) * (x - f.lx) + (y - f.ly) * (y - f.ly));
        int rr = isqrt_fast((x - f.rx) * (x - f.rx) + (y - f.ry) * (y - f.ry));
        int ph = (int)(s_time_s * 20.0f);
        if ((rl < 28 && ((rl + ph) % 10 < 5)) || (rr < 28 && ((rr + ph + 4) % 10 < 5))) {
            return pack_rgb(205, 155, 255);
        }
        return pack_c(bg);
    }

    /* --- DEFAULT / HAPPY / WINK / SURPRISED / SHY / SCARED / COLD / BORED / VOICE STATES --- */
    rgb_t eye_c = (s_speaking) ? (rgb_t){105, 240, 220} :
                  (s_listening) ? (rgb_t){115, 245, 185} :
                  (s_thinking) ? (rgb_t){160, 215, 255} :
                  (s_emo == EMO_SHY) ? (rgb_t){255, 165, 200} :
                  (s_emo == EMO_SURPRISED) ? (rgb_t){255, 225, 105} :
                  (s_emo == EMO_SUSPICIOUS) ? (rgb_t){205, 240, 115} :
                  (s_emo == EMO_COLD) ? (rgb_t){160, 235, 255} :
                  (s_emo == EMO_BORED) ? (rgb_t){165, 180, 220} :
                  (rgb_t){105, 215, 255}; /* Sky-blue robot visor khas Nemo */

    int hw = (s_emo == EMO_SURPRISED) ? 31 : 30;
    int hh = (s_emo == EMO_SURPRISED) ? 34 :
             (s_emo == EMO_BORED || s_emo == EMO_SUSPICIOUS) ? 16 : 28;
    int rr = (s_emo == EMO_SURPRISED) ? 20 : 18;

    /* Cute soft blush ovals for friendly expressions */
    if (s_emo == EMO_HAPPY || s_emo == EMO_WINK || s_emo == EMO_SHY || s_speaking || s_listening) {
        rgb_t cheek = (s_emo == EMO_SHY) ? (rgb_t){255, 125, 165} : (rgb_t){235, 130, 160};
        bg = apply_blush(bg, x, y, 52, 188, 150 + f.bob, cheek, (s_emo == EMO_SHY) ? 200 : 155);
    }

    /* Soft outer LED glow around squircle eyes */
    int dl = squircle_dist(x, y, f.lx, f.ly, hw, hh, rr);
    int dr = squircle_dist(x, y, f.rx, f.ry, hw, hh, rr);
    if (dl > 0 && dl <= 7 && s_emo != EMO_WINK) bg = add_c(bg, eye_c, ((8 - dl) * 70) / 8);
    if (dr > 0 && dr <= 7) bg = add_c(bg, eye_c, ((8 - dr) * 70) / 8);

    /* Left eye (wink arc for EMO_WINK) */
    if (s_emo == EMO_WINK) {
        int dlx = x - f.lx;
        if (abs(dlx) <= 26 && abs(y - (f.ly + 4 + (dlx * dlx) / 36)) <= 6) {
            return pack_c(eye_c);
        }
    } else if (dl <= 0) {
        /* Cute smiling upward curve cut at bottom for HAPPY */
        if (s_emo == EMO_HAPPY && !s_speaking && !s_listening && !s_thinking) {
            int dx = x - f.lx;
            if (y > f.ly + hh - 10 + (dx * dx) / 75) return pack_c(bg);
        }
        return pack_c(eye_c);
    }

    /* Right eye */
    if (dr <= 0) {
        if (s_emo == EMO_HAPPY && !s_speaking && !s_listening && !s_thinking) {
            int dx = x - f.rx;
            if (y > f.ry + hh - 10 + (dx * dx) / 75) return pack_c(bg);
        }
        return pack_c(eye_c);
    }

    /* Voice state visualizers underneath visor eyes (futuristic LED visor, tanpa bentuk "O") */
    if (s_speaking) {
        /* 7-bar smooth pill neon equalizer mouth (tengah lebih tinggi, animasi halus) */
        static const float weights[7] = {0.45f, 0.72f, 0.92f, 1.0f, 0.92f, 0.72f, 0.45f};
        for (int i = 0; i < 7; i++) {
            int bx = 78 + i * 14;
            float w = 0.5f + 0.5f * sinf(s_time_s * 14.0f + (float)i * 1.1f);
            float w2 = 0.5f + 0.5f * sinf(s_time_s * 8.5f - (float)i * 0.7f);
            int bh = 4 + (int)((w * 0.65f + w2 * 0.35f) * weights[i] * 14.0f);
            if (in_round_rect(x, y, bx, 174, 3, bh, 3)) {
                return pack_c(eye_c);
            }
            if (in_round_rect(x, y, bx, 174, 5, bh + 2, 5)) {
                return pack_c(add_c(bg, eye_c, 65));
            }
        }
    } else if (s_thinking) {
        /* 3 rounded bouncing pills with soft glow */
        rgb_t cols[3] = {{145, 220, 255}, {120, 245, 215}, {255, 224, 120}};
        for (int i = 0; i < 3; i++) {
            int bx = 94 + i * 26;
            float bob = sinf(s_time_s * 6.5f - (float)i * 0.9f);
            int by = 174 - (int)(bob * 6.0f);
            int hw = 6 + (bob > 0.3f ? 1 : 0);
            if (in_round_rect(x, y, bx, by, hw, 4, 4)) return pack_c(cols[i]);
            if (in_round_rect(x, y, bx, by, hw + 2, 6, 6)) return pack_c(add_c(bg, cols[i], 60));
        }
    } else if (s_listening) {
        /* Sleek wide breathing LED pill bar (5 segmen halus) — bukan lingkaran "O" */
        int pulse_w = (int)(sinf(s_time_s * 3.8f) * 6.0f);
        if (in_round_rect(x, y, 120, 174, 30 + pulse_w, 4, 4)) {
            float shimmer = 0.5f + 0.5f * sinf(s_time_s * 5.0f - (float)(x - 90) * 0.09f);
            rgb_t c = lerp_c((rgb_t){75, 210, 165}, (rgb_t){155, 255, 215}, (int)(shimmer * 255.0f));
            return pack_c(c);
        }
        if (in_round_rect(x, y, 120, 174, 34 + pulse_w, 7, 7)) {
            return pack_c(add_c(bg, (rgb_t){105, 235, 185}, 55));
        }
    } else if (s_emo == EMO_WINK && in_star4(x, y, 206, 56, 9 + (f.pulse / 35))) {
        return pack_rgb(255, 238, 145);
    } else if (s_emo == EMO_SURPRISED) {
        if (in_ellipse(x, y, 120, 170, 9, 11)) return pack_c(eye_c);
    } else if (s_emo == EMO_SCARED) {
        /* Tetesan keringat besar yang meluncur pelan di pelipis kanan */
        int sy = 44 + (f.drop_y % 28);
        if (in_sweat_drop(x, y, 198, sy, 8)) {
            return in_ellipse(x, y, 195, sy + 2, 2, 3) ? pack_rgb(225, 250, 255) : pack_rgb(120, 210, 255);
        }
        /* Mulut kecil gemetar */
        if (in_ellipse(x, y, 120 + f.shiver_x, 174, 8, 6)) return pack_c(eye_c);
    } else if (s_emo == EMO_COLD) {
        /* Kepingan salju melayang di sekitar wajah */
        int y1 = 42 + (f.drop_y % 36);
        int y2 = 60 + ((f.drop_y + 18) % 36);
        int y3 = 166 + (f.float_y / 2);
        if (in_snowflake(x, y, 36 + f.shiver_x, y1, 9)) return pack_rgb(225, 248, 255);
        if (in_snowflake(x, y, 204 - f.shiver_x, y2, 8)) return pack_rgb(195, 238, 255);
        if (in_snowflake(x, y, 198, y3, 6)) return pack_rgb(215, 245, 255);
    }

    return pack_c(bg);
}

/* --- Cute kid-friendly CLOCK renderer (JAM) --- */
static uint16_t shade_clock_pixel(int x, int y)
{
    rgb_t bg = lerp_c((rgb_t){22, 32, 54}, (rgb_t){16, 22, 38}, (y * 256) / TFT_HEIGHT);

    int dx = x - 120, dy = y - 120;
    int r = isqrt_fast(dx * dx + dy * dy);

    /* Chunky pastel sky-blue → mint progress ring */
    if (r >= 88 && r <= 102) {
        float ang = atan2f((float)dy, (float)dx) + 1.57079f;
        if (ang < 0.0f) ang += 6.28318f;
        float frac = ang / 6.28318f;
        float target = (float)f.sec / 60.0f;
        if (frac <= target) {
            int t = (int)(frac * 256.0f);
            return pack_c(lerp_c((rgb_t){125, 205, 255}, (rgb_t){145, 240, 195}, t));
        }
        return pack_rgb(40, 54, 78);
    }

    /* Cute smiling moon top-right */
    if ((x - 204) * (x - 204) + (y - 36) * (y - 36) <= 13 * 13) {
        if (abs(x - 200) <= 2 && abs(y - 34) <= 2) return pack_rgb(30, 42, 66);
        if (abs(x - 208) <= 2 && abs(y - 34) <= 2) return pack_rgb(30, 42, 66);
        return pack_rgb(225, 238, 255);
    }
    /* Cute twinkling stars */
    if (in_star4(x, y, 42, 56, 7) || in_star4(x, y, 168, 76, 6 + (f.pulse / 35)) || in_star4(x, y, 92, 166, 6)) {
        return pack_rgb(255, 232, 135);
    }

    /* Big bubbly white clock digits */
    if (hit_text_bubbly(x, y, f.clock_time, 120, 118, 6)) return pack_rgb(255, 255, 255);

    /* Pastel mint pill badge for date */
    if (in_round_rect(x, y, 120, 186, 58, 15, 13)) {
        if (hit_text_bubbly(x, y, f.clock_date, 120, 186, 2)) return pack_rgb(26, 38, 56);
        return pack_rgb(165, 235, 195);
    }

    return pack_c(bg);
}

/* --- Cute kid-friendly WEATHER renderer (CERAH / BERAWAN / HUJAN) --- */
static uint16_t shade_weather_pixel(int x, int y)
{
    int vgrad = (y * 256) / TFT_HEIGHT;
    if (!s_weather_valid) {
        /* Fallback ramah jika belum pernah menerima data cuaca dari backend */
        rgb_t bg = lerp_c((rgb_t){44, 68, 102}, (rgb_t){64, 92, 130}, vgrad);
        int bob = f.bob;
        bool cloud = ((x - 98) * (x - 98) + (y - (78 + bob)) * (y - (78 + bob)) <= 18 * 18) ||
                     ((x - 120) * (x - 120) + (y - (66 + bob)) * (y - (66 + bob)) <= 24 * 24) ||
                     ((x - 142) * (x - 142) + (y - (78 + bob)) * (y - (78 + bob)) <= 18 * 18) ||
                     in_round_rect(x, y, 120, 84 + bob, 38, 12, 10);
        if (cloud) {
            return pack_c(lerp_c((rgb_t){245, 250, 255}, (rgb_t){195, 215, 238}, ((y - 42) * 256) / 56));
        }
        if (hit_text_bubbly(x, y, "MENUNGGU", 120, 144, 3)) return pack_rgb(255, 255, 255);
        if (hit_text_bubbly(x, y, "DATA CUACA", 120, 174, 2)) return pack_rgb(195, 222, 250);
        for (int i = 0; i < 3; i++) {
            int dx = 104 + i * 16;
            int active = ((int)(s_time_s * 3.0f) % 3) == i;
            if ((x - dx) * (x - dx) + (y - 202) * (y - 202) <= (active ? 25 : 12)) {
                return active ? pack_rgb(150, 225, 255) : pack_rgb(95, 130, 170);
            }
        }
        return pack_c(bg);
    }

    bool rainy = (s_weather_kind == WEATHER_RAINY);
    rgb_t bg = rainy
                   ? lerp_c((rgb_t){46, 62, 84}, (rgb_t){66, 86, 112}, vgrad)
                   : lerp_c((rgb_t){88, 178, 252}, (rgb_t){150, 214, 255}, vgrad);
    rgb_t fg_main = {255, 255, 255};
    rgb_t pill_bg = rainy ? (rgb_t){96, 122, 152} : (rgb_t){115, 190, 248};
    rgb_t fg_sub  = rainy ? (rgb_t){215, 235, 255} : (rgb_t){255, 255, 255};

    /* --- Cute weather icon at top --- */
    if (!rainy) {
        /* Smiling golden cartoon sun behind fluffy white cloud */
        int sx = 96, sy = 64;
        int ds = isqrt_fast((x - sx) * (x - sx) + (y - sy) * (y - sy));
        if (ds <= 24) {
            /* Sun face eyes & smile */
            if (ds <= 22) {
                if ((abs(x - (sx - 7)) <= 2 && abs(y - (sy - 3)) <= 3) ||
                    (abs(x - (sx + 7)) <= 2 && abs(y - (sy - 3)) <= 3)) {
                    return pack_rgb(95, 62, 30);
                }
                int mx = x - sx;
                if (abs(mx) <= 7 && abs(y - (sy + 6 - (mx * mx) / 14)) <= 2) return pack_rgb(95, 62, 30);
                return pack_rgb(255, 224, 92);
            }
            return pack_rgb(255, 185, 58);
        }
        /* Rays */
        if (ds >= 27 && ds <= 35 && ((int)((atan2f((float)(y - sy), (float)(x - sx)) + 3.14159f) * 1.91f) % 2 == 0)) {
            return pack_rgb(255, 200, 75);
        }
    }

    /* Fluffy rounded white cloud */
    int cy_c = rainy ? 68 : 80;
    int cx_c = rainy ? 120 : 138;
    bool cloud = ((x - (cx_c - 22)) * (x - (cx_c - 22)) + (y - (cy_c + 6)) * (y - (cy_c + 6)) <= 18 * 18) ||
                 ((x - cx_c) * (x - cx_c) + (y - (cy_c - 6)) * (y - (cy_c - 6)) <= 24 * 24) ||
                 ((x - (cx_c + 22)) * (x - (cx_c + 22)) + (y - (cy_c + 6)) * (y - (cy_c + 6)) <= 18 * 18) ||
                 in_round_rect(x, y, cx_c, cy_c + 12, 38, 12, 10);
    if (cloud) {
        if (rainy) {
            /* Sleepy smiling rain cloud! */
            int ex1 = x - (cx_c - 10), ex2 = x - (cx_c + 10);
            if ((abs(ex1) <= 5 && abs(y - (cy_c + 6 + (ex1 * ex1) / 12)) <= 1) ||
                (abs(ex2) <= 5 && abs(y - (cy_c + 6 + (ex2 * ex2) / 12)) <= 1)) {
                return pack_rgb(55, 72, 96);
            }
            if (in_ellipse(x, y, cx_c - 19, cy_c + 11, 5, 3) || in_ellipse(x, y, cx_c + 19, cy_c + 11, 5, 3)) {
                return pack_rgb(255, 170, 190);
            }
            int mx = x - cx_c;
            if (abs(mx) <= 6 && abs(y - (cy_c + 13 - (mx * mx) / 16)) <= 1) return pack_rgb(55, 72, 96);
        }
        int gt = ((y - (cy_c - 26)) * 256) / 52;
        return pack_c(lerp_c((rgb_t){255, 255, 255}, rainy ? (rgb_t){205, 222, 238} : (rgb_t){230, 244, 255}, gt));
    }

    /* Animated raindrops for HUJAN */
    if (rainy) {
        for (int i = 0; i < 4; i++) {
            int rx = 92 + i * 19;
            int ry = 94 + ((f.drop_y + i * 11) % 24);
            if (abs(x - rx) <= 2 && y >= ry && y <= ry + 7) {
                return pack_rgb(130, 215, 255);
            }
        }
    }

    /* Big bubbly temperature */
    if (hit_text_bubbly(x, y, f.weather_temp, 120, 140, 5)) return pack_c(fg_main);
    if (hit_text_bubbly(x, y, f.weather_desc_up, 120, 174, 2)) return pack_c(fg_sub);

    /* Wind pill at bottom */
    if (in_round_rect(x, y, 120, 202, 74, 13, 12)) {
        if (hit_text_bubbly(x, y, f.weather_wind, 120, 202, 2)) return pack_c(fg_main);
        return pack_c(pill_bg);
    }

    return pack_c(bg);
}

static void render_frame(void)
{
    if (!s_panel) return;
    prepare_frame(esp_timer_get_time() / 1000);
    int buf_idx = 0;
    for (int y0 = 0; y0 < TFT_HEIGHT; y0 += STRIP_H) {
        uint16_t *strip = s_strip[buf_idx];
        for (int row = 0; row < STRIP_H; row++) {
            int y = y0 + row;
            uint16_t *line = strip + row * TFT_WIDTH;
            if (s_mode == MODE_FACE) {
                for (int x = 0; x < TFT_WIDTH; x++) line[x] = shade_face_pixel(x, y);
            } else if (s_mode == MODE_CLOCK) {
                for (int x = 0; x < TFT_WIDTH; x++) line[x] = shade_clock_pixel(x, y);
            } else {
                for (int x = 0; x < TFT_WIDTH; x++) line[x] = shade_weather_pixel(x, y);
            }
            /* Subtle Wi-Fi / Setup indicator dot di pojok kiri atas (hanya saat offline/setup) */
            if ((!s_wifi_online || s_setup_mode) && y >= 8 && y <= 20) {
                int dy = y - 14;
                rgb_t dot_c = s_setup_mode ? (rgb_t){255, 195, 70} : (rgb_t){255, 105, 105};
                for (int x = 8; x <= 20; x++) {
                    int dx = x - 14;
                    if (dx * dx + dy * dy <= 25) {
                        line[x] = pack_c(dot_c);
                    }
                }
            }
        }
        esp_lcd_panel_draw_bitmap(s_panel, 0, y0, TFT_WIDTH, y0 + STRIP_H, strip);
        buf_idx ^= 1;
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
#if TFT_ROTATION_DEG == 90
    esp_lcd_panel_swap_xy(s_panel, true);
    esp_lcd_panel_mirror(s_panel, true, false);
#elif TFT_ROTATION_DEG == 180
    esp_lcd_panel_swap_xy(s_panel, false);
    esp_lcd_panel_mirror(s_panel, true, true);
#elif TFT_ROTATION_DEG == 270
    esp_lcd_panel_swap_xy(s_panel, true);
    esp_lcd_panel_mirror(s_panel, false, true);
#endif
    esp_lcd_panel_invert_color(s_panel, true);
    esp_lcd_panel_disp_on_off(s_panel, true);

    s_weather_kind = classify_weather(s_weather_desc);
    s_dirty = true;
    render_frame();
    ESP_LOGI(TAG, "ST7789 240x240 kawaii kid-friendly renderer ready");
}

void display_tft_set_rotation(int deg)
{
    if (!s_panel) return;
    if (deg == 90) {
        esp_lcd_panel_swap_xy(s_panel, true);
        esp_lcd_panel_mirror(s_panel, true, false);
    } else if (deg == 180) {
        esp_lcd_panel_swap_xy(s_panel, false);
        esp_lcd_panel_mirror(s_panel, true, true);
    } else if (deg == 270) {
        esp_lcd_panel_swap_xy(s_panel, true);
        esp_lcd_panel_mirror(s_panel, false, true);
    } else {
        esp_lcd_panel_swap_xy(s_panel, false);
        esp_lcd_panel_mirror(s_panel, false, false);
    }
    s_dirty = true;
    ESP_LOGI(TAG, "Display rotation updated to %d deg", deg);
}

void display_tft_set_emotion(const char *emotion)
{
    if (emotion && strcmp(emotion, "sleepy") == 0) {
        s_sleeping = true;
        s_dirty = true;
        return;
    }
    s_emo = parse_emotion(emotion);
    s_sleeping = false;
    s_dirty = true;
}

void display_tft_set_wifi_status(bool online, bool setup_mode)
{
    if (s_wifi_online != online || s_setup_mode != setup_mode) {
        s_wifi_online = online;
        s_setup_mode = setup_mode;
        s_dirty = true;
    }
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
    s_thinking = (strcmp(state, "thinking") == 0);
    if (strcmp(state, "sleep") == 0) {
        s_sleeping = true;
        s_speaking = false;
        s_listening = false;
        s_thinking = false;
    }
    s_dirty = true;
}

void display_tft_set_sleeping(bool sleeping)
{
    s_sleeping = sleeping;
    if (sleeping) {
        s_speaking = false;
        s_listening = false;
        s_thinking = false;
    }
    s_dirty = true;
}

void display_tft_set_weather(float temp_c, const char *desc, float wind_kmh)
{
    s_weather_temp = temp_c;
    s_weather_wind = wind_kmh;
    s_weather_valid = true;
    if (desc) {
        strncpy(s_weather_desc, desc, sizeof(s_weather_desc) - 1);
        s_weather_desc[sizeof(s_weather_desc) - 1] = '\0';
        s_weather_kind = classify_weather(s_weather_desc);
    }
    if (s_mode == MODE_WEATHER) s_dirty = true;
}

void display_tft_tick(void)
{
    int64_t now = esp_timer_get_time() / 1000;
    int interval_ms = s_sleeping ? 110 : (s_speaking || s_thinking ? 45 : 65);
    if ((now - s_last_frame_ms) >= interval_ms) {
        s_last_frame_ms = now;
        s_dirty = true;
    }
    if (s_dirty) {
        render_frame();
    }
}

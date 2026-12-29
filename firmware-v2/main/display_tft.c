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

typedef enum {
    WEATHER_SUNNY = 0,
    WEATHER_CLOUDY,
    WEATHER_RAINY,
    WEATHER_STORM,
} weather_kind_t;

typedef struct {
    uint8_t r, g, b;
} rgb_t;

typedef struct {
    rgb_t top;        /* Warna gradasi atas mata */
    rgb_t bot;        /* Warna gradasi bawah mata */
    rgb_t glow;       /* Aura halus & aksen latar */
    rgb_t cheek;      /* Warna pipi merona */
    bool has_cheek;
} emo_palette_t;

static nemo_emo_t s_emo = EMO_HAPPY;
static nemo_mode_t s_mode = MODE_FACE;
static bool s_sleeping = false;
static bool s_speaking = false;
static bool s_listening = false;
static bool s_thinking = false;
static bool s_dirty = true;
static float s_weather_temp = 28.0f;
static float s_weather_wind = 8.0f;
static char s_weather_desc[32] = "CERAH";
static weather_kind_t s_weather_kind = WEATHER_SUNNY;

static int64_t s_last_frame_ms = 0;
static float s_time_s = 0.0f;

/* Gaze tracking & natural blinking */
static float s_gaze_x = 0.0f, s_gaze_y = 0.0f;
static float s_gaze_tx = 0.0f, s_gaze_ty = 0.0f;
static int64_t s_next_gaze_ms = 0;

static float s_blink = 0.0f; /* 0 = open, 1 = closed */
static int64_t s_blink_start_ms = 0;
static int64_t s_next_blink_ms = 2400;

/* Precomputed per-frame animation state (membuat inner loop super cepat) */
static struct {
    int lx, ly;            /* Pusat mata kiri */
    int rx, ry;            /* Pusat mata kanan */
    int eye_hw, eye_hh;    /* Setengah lebar & tinggi mata */
    int eye_r;             /* Radius sudut mata */
    int lx_off, ly_off;    /* Offset pupil/kilau */
    int gx, gy;            /* Offset gaze integer */
    int bob;               /* Gerak napas naik-turun */
    int shiver_x;          /* Getar untuk scared/cold */
    int eq_h[5];           /* Tinggi 5 bar equalizer suara */
    int pulse;             /* 0..100 animasi denyut */
    int sec;               /* Detik 0..59 untuk arc clock */
    int sec_x, sec_y;      /* Titik ujung arc detik */
    int think_x[3], think_y[3]; /* 3 titik orbit thinking */
    int drop_y;            /* Posisi jatuh air mata / hujan */
    int float_y;           /* Posisi melayang Zzz / heart / sparkle */
    int ray_phase;         /* Fase sinar matahari */
    bool colon_on;
    emo_palette_t pal;
    char clock_time[16];
    char clock_label[16];
    char weather_temp[16];
    char weather_wind[24];
    char weather_desc_up[32];
} f;

static inline uint16_t pack_rgb565(uint8_t r, uint8_t g, uint8_t b)
{
    uint16_t v = ((uint16_t)(r & 0xF8) << 8) | ((uint16_t)(g & 0xFC) << 3) | (b >> 3);
    /* Byte-swap untuk SPI big-endian ST7789 */
    return (uint16_t)((v >> 8) | (v << 8));
}

static inline uint16_t pack_c(rgb_t c)
{
    return pack_rgb565(c.r, c.g, c.b);
}

static inline rgb_t lerp_rgb(rgb_t a, rgb_t b, int t256)
{
    if (t256 <= 0) return a;
    if (t256 >= 256) return b;
    rgb_t out;
    out.r = (uint8_t)(a.r + (((int)b.r - (int)a.r) * t256 >> 8));
    out.g = (uint8_t)(a.g + (((int)b.g - (int)a.g) * t256 >> 8));
    out.b = (uint8_t)(a.b + (((int)b.b - (int)a.b) * t256 >> 8));
    return out;
}

static inline rgb_t add_rgb(rgb_t a, rgb_t b, int scale256)
{
    int r = a.r + ((b.r * scale256) >> 8);
    int g = a.g + ((b.g * scale256) >> 8);
    int bl = a.b + ((b.b * scale256) >> 8);
    return (rgb_t){
        (uint8_t)(r > 255 ? 255 : r),
        (uint8_t)(g > 255 ? 255 : g),
        (uint8_t)(bl > 255 ? 255 : bl),
    };
}

static emo_palette_t palette_for_emo(nemo_emo_t e)
{
    switch (e) {
    case EMO_HAPPY:
        return (emo_palette_t){{120, 250, 255}, {0, 185, 255}, {0, 140, 200}, {255, 115, 155}, true};
    case EMO_LAUGH:
        return (emo_palette_t){{255, 240, 110}, {255, 165, 30}, {200, 120, 10}, {255, 120, 110}, true};
    case EMO_LOVE:
        return (emo_palette_t){{255, 140, 195}, {255, 45, 120}, {210, 30, 100}, {255, 95, 145}, true};
    case EMO_WINK:
        return (emo_palette_t){{110, 255, 225}, {0, 195, 205}, {0, 130, 160}, {255, 120, 165}, true};
    case EMO_COOL:
        return (emo_palette_t){{90, 255, 190}, {0, 195, 155}, {0, 125, 100}, {0, 0, 0}, false};
    case EMO_SURPRISED:
        return (emo_palette_t){{255, 250, 155}, {255, 200, 60}, {190, 150, 30}, {255, 150, 130}, false};
    case EMO_SCARED:
        return (emo_palette_t){{205, 225, 255}, {120, 140, 255}, {90, 90, 180}, {0, 0, 0}, false};
    case EMO_SUSPICIOUS:
        return (emo_palette_t){{225, 255, 110}, {130, 210, 45}, {90, 140, 20}, {0, 0, 0}, false};
    case EMO_ANGRY:
        return (emo_palette_t){{255, 135, 60}, {255, 35, 40}, {200, 20, 20}, {0, 0, 0}, false};
    case EMO_SAD:
        return (emo_palette_t){{135, 205, 255}, {55, 115, 240}, {35, 70, 165}, {0, 0, 0}, false};
    case EMO_SHY:
        return (emo_palette_t){{255, 185, 215}, {255, 115, 165}, {180, 75, 125}, {255, 100, 140}, true};
    case EMO_DIZZY:
        return (emo_palette_t){{220, 145, 255}, {110, 90, 255}, {140, 60, 210}, {0, 0, 0}, false};
    case EMO_COLD:
        return (emo_palette_t){{215, 250, 255}, {95, 200, 255}, {60, 145, 205}, {0, 0, 0}, false};
    case EMO_BORED:
        return (emo_palette_t){{185, 195, 235}, {115, 125, 185}, {70, 80, 135}, {0, 0, 0}, false};
    }
    return (emo_palette_t){{120, 250, 255}, {0, 185, 255}, {0, 140, 200}, {255, 115, 155}, true};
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

static weather_kind_t classify_weather(const char *desc)
{
    if (!desc || !*desc) return WEATHER_SUNNY;
    char low[32];
    size_t i = 0;
    for (; desc[i] && i < sizeof(low) - 1; i++) {
        low[i] = (char)tolower((unsigned char)desc[i]);
    }
    low[i] = '\0';
    if (strstr(low, "petir") || strstr(low, "badai") || strstr(low, "thunder") || strstr(low, "storm")) {
        return WEATHER_STORM;
    }
    if (strstr(low, "hujan") || strstr(low, "gerimis") || strstr(low, "rain") || strstr(low, "drizzle") || strstr(low, "shower")) {
        return WEATHER_RAINY;
    }
    if (strstr(low, "awan") || strstr(low, "mendung") || strstr(low, "kabut") || strstr(low, "cloud") || strstr(low, "overcast") || strstr(low, "fog")) {
        return WEATHER_CLOUDY;
    }
    return WEATHER_SUNNY;
}

static inline int isqrt_fast(int v)
{
    if (v <= 0) return 0;
    int r = 0;
    int bit = 1 << 14;
    while (bit > v) bit >>= 2;
    while (bit != 0) {
        if (v >= r + bit) {
            v -= r + bit;
            r = (r >> 1) + bit;
        } else {
            r >>= 1;
        }
        bit >>= 2;
    }
    return r;
}

static inline bool in_rounded_rect(int x, int y, int cx, int cy, int hw, int hh, int r)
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

static inline int rounded_rect_dist(int x, int y, int cx, int cy, int hw, int hh, int r)
{
    if (r > hw) r = hw;
    if (r > hh) r = hh;
    int dx = abs(x - cx) - (hw - r);
    int dy = abs(y - cy) - (hh - r);
    if (dx <= 0 && dy <= 0) {
        return -1;
    }
    if (dx < 0) dx = 0;
    if (dy < 0) dy = 0;
    return isqrt_fast(dx * dx + dy * dy) - r;
}

static bool in_heart_i(int x, int y, int cx, int cy, int size)
{
    /* Fast fixed-point heart silhouette */
    int dx = x - cx;
    int dy = -(y - cy) + size / 6;
    if (abs(dx) > size * 3 / 2 || abs(dy) > size * 3 / 2) return false;
    float nx = (float)dx / (float)size;
    float ny = (float)dy / (float)size;
    float a = nx * nx + ny * ny - 1.0f;
    return (a * a * a - nx * nx * ny * ny * ny) <= 0.0f;
}

static inline bool in_sparkle(int x, int y, int cx, int cy, int r)
{
    int dx = abs(x - cx);
    int dy = abs(y - cy);
    if (dx > r || dy > r) return false;
    return (dx <= 1 && dy <= r) || (dy <= 1 && dx <= r) || (dx + dy <= r / 2);
}

/* Compact 5x7 ASCII bitmap font (A-Z, 0-9, :, ., -, /, *, %, space) */
static const uint8_t *glyph_5x7(char c)
{
    static const uint8_t g_sp[5]    = {0x00,0x00,0x00,0x00,0x00};
    static const uint8_t g_dot[5]   = {0x00,0x60,0x60,0x00,0x00};
    static const uint8_t g_dash[5]  = {0x08,0x08,0x08,0x08,0x08};
    static const uint8_t g_slash[5] = {0x20,0x10,0x08,0x04,0x02};
    static const uint8_t g_colon[5] = {0x00,0x36,0x36,0x00,0x00};
    static const uint8_t g_deg[5]   = {0x00,0x06,0x09,0x06,0x00};
    static const uint8_t g_pct[5]   = {0x23,0x13,0x08,0x64,0x62};
    static const uint8_t g_dig[10][5] = {
        {0x3E,0x51,0x49,0x45,0x3E}, {0x00,0x42,0x7F,0x40,0x00},
        {0x42,0x61,0x51,0x49,0x46}, {0x21,0x41,0x45,0x4B,0x31},
        {0x18,0x14,0x12,0x7F,0x10}, {0x27,0x45,0x45,0x45,0x39},
        {0x3C,0x4A,0x49,0x49,0x30}, {0x01,0x71,0x09,0x05,0x03},
        {0x36,0x49,0x49,0x49,0x36}, {0x06,0x49,0x49,0x29,0x1E},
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
    if (c == '%') return g_pct;
    return g_sp;
}

static bool hit_text_5x7(int px, int py, const char *txt, int cx, int cy, int scale)
{
    if (!txt || !*txt || scale <= 0) return false;
    int len = (int)strlen(txt);
    int total_w = len * 6 * scale - scale;
    int x0 = cx - total_w / 2;
    int y0 = cy - (7 * scale) / 2;
    if (py < y0 || py >= y0 + 7 * scale) return false;
    if (px < x0 || px >= x0 + total_w) return false;
    int rx = px - x0;
    int ch_idx = rx / (6 * scale);
    int col_in = (rx % (6 * scale)) / scale;
    if (col_in >= 5) return false;
    int row = (py - y0) / scale;
    const uint8_t *g = glyph_5x7(txt[ch_idx]);
    return (g[col_in] & (1 << row)) != 0;
}

static void prepare_frame_state(int64_t now_ms)
{
    s_time_s = (float)now_ms * 0.001f;
    f.pal = palette_for_emo(s_emo);

    /* Natural random gaze saccades */
    if (s_thinking) {
        s_gaze_tx = 6.0f;
        s_gaze_ty = -8.0f;
    } else if (s_listening) {
        s_gaze_tx = 0.0f;
        s_gaze_ty = -2.0f;
    } else if (s_emo == EMO_SHY) {
        s_gaze_tx = -5.0f;
        s_gaze_ty = 6.0f;
    } else if (s_emo == EMO_SUSPICIOUS) {
        s_gaze_tx = sinf(s_time_s * 1.1f) * 8.0f;
        s_gaze_ty = -1.0f;
    } else if (now_ms >= s_next_gaze_ms) {
        int32_t rx = (int32_t)(esp_random() % 17) - 8; /* -8..+8 */
        int32_t ry = (int32_t)(esp_random() % 11) - 5; /* -5..+5 */
        s_gaze_tx = (float)rx;
        s_gaze_ty = (float)ry;
        s_next_gaze_ms = now_ms + 1400 + (esp_random() % 2600);
    }
    s_gaze_x += (s_gaze_tx - s_gaze_x) * 0.25f;
    s_gaze_y += (s_gaze_ty - s_gaze_y) * 0.25f;
    f.gx = (int)s_gaze_x;
    f.gy = (int)s_gaze_y;

    /* Natural smooth blink */
    if (!s_sleeping && !s_speaking && s_emo != EMO_LAUGH && s_emo != EMO_LOVE) {
        if (now_ms >= s_next_blink_ms) {
            s_blink_start_ms = now_ms;
            s_next_blink_ms = now_ms + 2600 + (esp_random() % 3400);
        }
        int64_t bt = now_ms - s_blink_start_ms;
        if (bt >= 0 && bt < 200) {
            float p = (float)bt / 200.0f;
            s_blink = sinf(p * 3.14159f);
        } else {
            s_blink = 0.0f;
        }
    } else {
        s_blink = 0.0f;
    }

    /* Breathing bob & pulse */
    f.bob = (int)(sinf(s_time_s * (s_speaking ? 7.5f : 2.1f)) * (s_speaking ? 3.5f : 3.0f));
    f.pulse = (int)((sinf(s_time_s * 4.5f) * 0.5f + 0.5f) * 100.0f);
    f.shiver_x = (s_emo == EMO_COLD || s_emo == EMO_SCARED)
                     ? (int)(sinf(s_time_s * 42.0f) * 2.5f)
                     : 0;

    /* Dimensi dasar mata per emosi */
    f.eye_hw = 35;
    f.eye_hh = 41;
    f.eye_r = 16;
    if (s_emo == EMO_SURPRISED || s_emo == EMO_SCARED) {
        f.eye_hw = 39;
        f.eye_hh = 47;
        f.eye_r = 22;
    } else if (s_emo == EMO_BORED || s_emo == EMO_SUSPICIOUS) {
        f.eye_hh = 20;
        f.eye_r = 10;
    } else if (s_emo == EMO_COOL) {
        f.eye_hw = 46;
        f.eye_hh = 25;
        f.eye_r = 11;
    } else if (s_listening) {
        f.eye_hw = 37;
        f.eye_hh = 44;
    }

    if (s_blink > 0.05f) {
        f.eye_hh = (int)((float)f.eye_hh * (1.0f - 0.90f * s_blink));
        if (f.eye_hh < 4) f.eye_hh = 4;
        if (f.eye_r > f.eye_hh) f.eye_r = f.eye_hh;
    }

    f.lx = 72 + f.gx + f.shiver_x;
    f.rx = 168 + f.gx + f.shiver_x;
    f.ly = 108 + f.gy + f.bob;
    f.ry = 108 + f.gy + f.bob;

    f.lx_off = f.gx / 2;
    f.ly_off = f.gy / 2;

    /* Equalizer 5 bar untuk mode speaking */
    for (int i = 0; i < 5; i++) {
        float wave = sinf(s_time_s * 14.0f + (float)i * 1.35f) * 0.5f + 0.5f;
        float mod = sinf(s_time_s * 6.3f + (float)i * 0.8f) * 0.35f + 0.65f;
        f.eq_h[i] = 4 + (int)(wave * mod * 15.0f);
    }

    /* 3 orbiting thinking dots */
    for (int i = 0; i < 3; i++) {
        float ang = s_time_s * 3.8f + (float)i * 2.09439f;
        f.think_x[i] = 120 + (int)(cosf(ang) * 26.0f);
        f.think_y[i] = 186 + (int)(sinf(ang) * 7.0f);
    }

    f.drop_y = (int)(fmodf(s_time_s * 55.0f, 70.0f));
    f.float_y = (int)(fmodf(s_time_s * 24.0f, 36.0f));
    f.ray_phase = (int)(s_time_s * 40.0f);

    /* Clock strings */
    time_t now = time(NULL);
    struct tm tinfo;
    localtime_r(&now, &tinfo);
    f.colon_on = ((now_ms / 500) % 2) == 0;
    if (tinfo.tm_year >= (2024 - 1900)) {
        snprintf(f.clock_time, sizeof(f.clock_time), f.colon_on ? "%02d:%02d" : "%02d %02d", tinfo.tm_hour, tinfo.tm_min);
        snprintf(f.clock_label, sizeof(f.clock_label), "WAKTU");
        f.sec = tinfo.tm_sec;
    } else {
        int64_t up_s = now_ms / 1000;
        snprintf(f.clock_time, sizeof(f.clock_time), f.colon_on ? "%02d:%02d" : "%02d %02d",
                 (int)((up_s / 60) % 100), (int)(up_s % 60));
        snprintf(f.clock_label, sizeof(f.clock_label), "UPTIME");
        f.sec = (int)(up_s % 60);
    }
    float sang = ((float)f.sec / 60.0f) * 6.28318f - 1.57079f;
    f.sec_x = 120 + (int)(cosf(sang) * 102.0f);
    f.sec_y = 120 + (int)(sinf(sang) * 102.0f);

    /* Weather strings */
    snprintf(f.weather_temp, sizeof(f.weather_temp), "%.0f*C", s_weather_temp);
    snprintf(f.weather_wind, sizeof(f.weather_wind), "WIND %.0f KM/H", s_weather_wind);
    size_t j = 0;
    const char *src = s_weather_desc[0] ? s_weather_desc : "CERAH";
    for (; src[j] && j < 18; j++) {
        f.weather_desc_up[j] = (char)toupper((unsigned char)src[j]);
    }
    f.weather_desc_up[j] = '\0';
}

static uint16_t shade_face_pixel(int x, int y)
{
    /* Latar gelap bergradasi + aura radial halus */
    int vgrad = (y * 256) / TFT_HEIGHT;
    rgb_t bg = s_sleeping
                   ? lerp_rgb((rgb_t){6, 8, 22}, (rgb_t){16, 12, 38}, vgrad)
                   : lerp_rgb((rgb_t){5, 9, 20}, (rgb_t){12, 18, 34}, vgrad);

    int dx_c = x - 120;
    int dy_c = y - 118;
    int d2_c = dx_c * dx_c + dy_c * dy_c;

    if (s_sleeping) {
        /* Aura malam lembut */
        if (d2_c < 95 * 95) {
            int g = ((95 * 95 - d2_c) * 32) / (95 * 95);
            bg = add_rgb(bg, (rgb_t){55, 85, 165}, g);
        }
        /* Bintang lembut di sudut */
        if (((x == 36 && y == 42) || (x == 60 && y == 28) || (x == 208 && y == 192)) && f.pulse > 35) {
            return pack_rgb565(175, 205, 255);
        }
        /* Mata terpejam melengkung manis */
        int breath = (f.bob / 2);
        int dlx = x - 74;
        int drx = x - 166;
        if (abs(dlx) <= 28) {
            int curve = 118 + breath + (dlx * dlx) / 95;
            if (abs(y - curve) <= 3) return pack_rgb565(120, 175, 235);
        }
        if (abs(drx) <= 28) {
            int curve = 118 + breath + (drx * drx) / 95;
            if (abs(y - curve) <= 3) return pack_rgb565(120, 175, 235);
        }
        /* 3 huruf Zzz melayang naik */
        if (hit_text_5x7(x, y, "Z", 184, 78 - f.float_y, 3)) {
            return pack_c(lerp_rgb((rgb_t){160, 210, 255}, bg, f.float_y * 4));
        }
        if (hit_text_5x7(x, y, "Z", 204, 58 - (f.float_y * 2 / 3), 2)) {
            return pack_c(lerp_rgb((rgb_t){120, 175, 240}, bg, f.float_y * 3));
        }
        if (hit_text_5x7(x, y, "Z", 166, 94 - (f.float_y / 2), 2)) {
            return pack_c(lerp_rgb((rgb_t){100, 150, 220}, bg, f.float_y * 3));
        }
        return pack_c(bg);
    }

    /* Aura radial lembut mengikuti warna emosi */
    if (d2_c < 115 * 115) {
        int g = ((115 * 115 - d2_c) * (s_speaking ? 68 : 42)) / (115 * 115);
        bg = add_rgb(bg, f.pal.glow, g);
    }

    /* Pipi merona lembut (blush gradient) */
    if (f.pal.has_cheek) {
        int d_bl = (x - (f.lx - 26)) * (x - (f.lx - 26)) / 2 + (y - (f.ly + 42)) * (y - (f.ly + 42));
        int d_br = (x - (f.rx + 26)) * (x - (f.rx + 26)) / 2 + (y - (f.ry + 42)) * (y - (f.ry + 42));
        int db = (d_bl < d_br) ? d_bl : d_br;
        if (db < 260) {
            int strength = ((260 - db) * (s_emo == EMO_SHY || s_emo == EMO_LOVE ? 185 : 110)) / 260;
            bg = add_rgb(bg, f.pal.cheek, strength);
        }
    }

    /* --- MATA --- */
    if (s_emo == EMO_LOVE) {
        int hsz = 27 + (f.pulse / 28);
        bool hl = in_heart_i(x, y, f.lx, f.ly, hsz);
        bool hr = in_heart_i(x, y, f.rx, f.ry, hsz);
        if (hl || hr) {
            int gy = ((y - (f.ly - hsz)) * 256) / (hsz * 2 + 1);
            rgb_t c = lerp_rgb(f.pal.top, f.pal.bot, gy);
            /* Kilau putih di lobus kiri hati */
            if (hl && (x - (f.lx - 9)) * (x - (f.lx - 9)) + (y - (f.ly - 10)) * (y - (f.ly - 10)) <= 22) c = (rgb_t){255, 240, 248};
            if (hr && (x - (f.rx - 9)) * (x - (f.rx - 9)) + (y - (f.ry - 10)) * (y - (f.ry - 10)) <= 22) c = (rgb_t){255, 240, 248};
            return pack_c(c);
        }
        /* Hati mini melayang */
        if (in_heart_i(x, y, 32, 68 - f.float_y, 7) || in_heart_i(x, y, 208, 76 - (f.float_y * 2 / 3), 6)) {
            return pack_rgb565(255, 110, 175);
        }
    } else if (s_emo == EMO_LAUGH) {
        /* Mata bulan sabit ceria ^ ^ */
        int dlx = x - f.lx;
        int drx = x - f.rx;
        if (abs(dlx) <= 30) {
            int arc = f.ly + 4 + (dlx * dlx) / 34;
            if (abs(y - arc) <= 6) {
                int gy = ((y - (f.ly - 10)) * 256) / 40;
                return pack_c(lerp_rgb(f.pal.top, f.pal.bot, gy));
            }
        }
        if (abs(drx) <= 30) {
            int arc = f.ry + 4 + (drx * drx) / 34;
            if (abs(y - arc) <= 6) {
                int gy = ((y - (f.ry - 10)) * 256) / 40;
                return pack_c(lerp_rgb(f.pal.top, f.pal.bot, gy));
            }
        }
        if (in_sparkle(x, y, 28, 62, 8 + (f.pulse / 30)) || in_sparkle(x, y, 212, 56, 7 + (f.pulse / 35))) {
            return pack_rgb565(255, 245, 150);
        }
    } else if (s_emo == EMO_COOL) {
        /* Kacamata hitam futuristik neon emerald + kilau diagonal */
        bool bar = (y >= f.ly - 10 && y <= f.ly + 2 && x >= 18 && x <= 222);
        int dl = rounded_rect_dist(x, y, 70, f.ly + 4, 46, 26, 10);
        int dr = rounded_rect_dist(x, y, 170, f.ry + 4, 46, 26, 10);
        if (dl <= 0 || dr <= 0 || bar) {
            int shine_x = (int)(fmodf(s_time_s * 110.0f, 340.0f)) - 50;
            bool gloss = abs((x - shine_x) + (y - f.ly)) < 8;
            if (gloss && (dl <= 0 || dr <= 0)) return pack_rgb565(225, 255, 245);
            if (dl > -3 || dr > -3) return pack_c(f.pal.top);
            int gy = ((y - (f.ly - 24)) * 256) / 52;
            return pack_c(lerp_rgb((rgb_t){20, 85, 78}, (rgb_t){8, 35, 34}, gy));
        }
    } else if (s_emo == EMO_DIZZY) {
        /* Mata spiral berputar */
        int dx_l = x - f.lx, dy_l = y - f.ly;
        int dx_r = x - f.rx, dy_r = y - f.ry;
        int rl = isqrt_fast(dx_l * dx_l + dy_l * dy_l);
        int rr = isqrt_fast(dx_r * dx_r + dy_r * dy_r);
        int phase = (int)(s_time_s * 22.0f);
        if (rl < 34 && ((rl + phase) % 12 < 5)) {
            return pack_c(lerp_rgb(f.pal.top, f.pal.bot, rl * 7));
        }
        if (rr < 34 && ((rr + phase + 4) % 12 < 5)) {
            return pack_c(lerp_rgb(f.pal.bot, f.pal.top, rr * 7));
        }
    } else {
        /* Mata utama berlapis gradient + outer glow + specular highlights */
        int l_hh = (s_emo == EMO_WINK) ? 6 : f.eye_hh;
        int dl = rounded_rect_dist(x, y, f.lx, f.ly, f.eye_hw, l_hh, f.eye_r);
        int dr = rounded_rect_dist(x, y, f.rx, f.ry, f.eye_hw, f.eye_hh, f.eye_r);

        /* Soft neon halo di sekitar mata */
        if (dl > 0 && dl <= 7) {
            bg = add_rgb(bg, f.pal.glow, ((8 - dl) * 90) / 8);
        }
        if (dr > 0 && dr <= 7) {
            bg = add_rgb(bg, f.pal.glow, ((8 - dr) * 90) / 8);
        }

        if (dl <= 0 || dr <= 0) {
            bool is_left = (dl <= 0);
            int cx = is_left ? f.lx : f.rx;
            int cy = is_left ? f.ly : f.ry;
            int hh = is_left ? l_hh : f.eye_hh;

            /* Potong sudut alis untuk ekspresi tegas */
            if (s_emo == EMO_ANGRY) {
                if (is_left && y < cy - hh + 4 + (x - (cx - f.eye_hw)) / 2) return pack_c(bg);
                if (!is_left && y < cy - hh + 4 + ((cx + f.eye_hw) - x) / 2) return pack_c(bg);
            } else if (s_emo == EMO_SAD) {
                if (is_left && y < cy - hh + 4 + ((cx + f.eye_hw) - x) / 2) return pack_c(bg);
                if (!is_left && y < cy - hh + 4 + (x - (cx - f.eye_hw)) / 2) return pack_c(bg);
            } else if (s_emo == EMO_SUSPICIOUS && is_left) {
                if (y < cy - hh / 3) return pack_c(bg);
            }

            int gy = ((y - (cy - hh)) * 256) / (hh * 2 + 1);
            rgb_t c = lerp_rgb(f.pal.top, f.pal.bot, gy);

            /* Highlight gloss ganda saat mata terbuka */
            if (hh >= 16) {
                int hx1 = cx - 10 + f.lx_off;
                int hy1 = cy - 12 + f.ly_off;
                int hx2 = cx + 11 + f.lx_off;
                int hy2 = cy + 10 + f.ly_off;
                if ((x - hx1) * (x - hx1) + (y - hy1) * (y - hy1) <= 64) {
                    return pack_rgb565(255, 255, 255);
                }
                if ((x - hx2) * (x - hx2) + (y - hy2) * (y - hy2) <= 16) {
                    return pack_rgb565(220, 245, 255);
                }
            }
            return pack_c(c);
        }

        /* FX ekstra per emosi */
        if (s_emo == EMO_WINK && in_sparkle(x, y, 28, 76, 8 + (f.pulse / 25))) {
            return pack_rgb565(255, 245, 160);
        }
        if (s_emo == EMO_SAD) {
            int ty = 148 + f.drop_y;
            if ((x - (f.rx + 18)) * (x - (f.rx + 18)) + (y - ty) * (y - ty) <= 28) {
                return pack_rgb565(120, 220, 255);
            }
        }
        if (s_emo == EMO_SCARED) {
            int sy = 52 + (f.drop_y / 2);
            if ((x - 204) * (x - 204) + (y - sy) * (y - sy) <= 32) {
                return pack_rgb565(135, 225, 255);
            }
        }
        if (s_emo == EMO_COLD) {
            int fx1 = 36, fy1 = (f.drop_y * 3) % 240;
            int fx2 = 204, fy2 = (f.drop_y * 2 + 120) % 240;
            if (in_sparkle(x, y, fx1, fy1, 5) || in_sparkle(x, y, fx2, fy2, 5)) {
                return pack_rgb565(215, 250, 255);
            }
        }
    }

    /* --- MULUT / INDIKATOR VOICE STATE --- */
    if (s_speaking) {
        /* Equalizer neon 5-bar hidup */
        for (int i = 0; i < 5; i++) {
            int bx = 84 + i * 18;
            int bh = f.eq_h[i];
            if (in_rounded_rect(x, y, bx, 184, 5, bh, 4)) {
                int gy = ((y - (184 - bh)) * 256) / (bh * 2 + 1);
                return pack_c(lerp_rgb((rgb_t){255, 255, 255}, f.pal.top, gy));
            }
        }
    } else if (s_thinking) {
        /* 3 titik orbit berwarna */
        for (int i = 0; i < 3; i++) {
            int d2 = (x - f.think_x[i]) * (x - f.think_x[i]) + (y - f.think_y[i]) * (y - f.think_y[i]);
            if (d2 <= 49) {
                rgb_t cols[3] = {{255, 215, 70}, {0, 235, 255}, {200, 120, 255}};
                return pack_c(cols[i]);
            }
        }
    } else if (s_listening) {
        /* Cincin gelombang hijau emerald berdenyut */
        int pr = 11 + (f.pulse / 14);
        int d = isqrt_fast((x - 120) * (x - 120) + (y - 188) * (y - 188));
        if (d <= 6) return pack_rgb565(120, 255, 175);
        if (abs(d - pr) <= 2) return pack_rgb565(40, 235, 140);
    } else if (s_emo == EMO_SURPRISED) {
        int d = isqrt_fast((x - 120) * (x - 120) + (y - 182) * (y - 182));
        if (d <= 12 && d >= 7) return pack_c(f.pal.top);
    } else if (s_emo == EMO_HAPPY || s_emo == EMO_LAUGH || s_emo == EMO_LOVE || s_emo == EMO_WINK) {
        /* Senyum melengkung manis */
        int mx = x - 120;
        int mw = (s_emo == EMO_LAUGH) ? 26 : 18;
        if (abs(mx) <= mw) {
            int curve = 186 - (mx * mx) / (s_emo == EMO_LAUGH ? 42 : 34);
            if (abs(y - curve) <= 3) return pack_c(lerp_rgb((rgb_t){255, 255, 255}, f.pal.top, 90));
        }
    } else if (s_emo == EMO_SAD || s_emo == EMO_ANGRY) {
        int mx = x - 120;
        if (abs(mx) <= 16) {
            int curve = 182 + (mx * mx) / 36;
            if (abs(y - curve) <= 3) return pack_c(f.pal.top);
        }
    }

    return pack_c(bg);
}

static uint16_t shade_clock_pixel(int x, int y)
{
    int vgrad = (y * 256) / TFT_HEIGHT;
    rgb_t bg = lerp_rgb((rgb_t){6, 12, 28}, (rgb_t){14, 18, 42}, vgrad);

    int dx = x - 120;
    int dy = y - 120;
    int r = isqrt_fast(dx * dx + dy * dy);

    /* Aura biru neon lembut di tengah */
    if (r < 92) {
        bg = add_rgb(bg, (rgb_t){0, 125, 210}, ((92 - r) * 40) / 92);
    }

    /* Cincin trek detik (background) */
    if (r >= 99 && r <= 105) {
        /* Hitung apakah sudut pixel berada di bawah progres detik */
        float ang = atan2f((float)dy, (float)dx) + 1.57079f;
        if (ang < 0.0f) ang += 6.28318f;
        float frac = ang / 6.28318f;
        float target = (float)f.sec / 60.0f;
        if (frac <= target) {
            int t = (int)(frac * 256.0f);
            return pack_c(lerp_rgb((rgb_t){0, 225, 255}, (rgb_t){155, 110, 255}, t));
        }
        return pack_rgb565(28, 42, 68);
    }

    /* Titik bercahaya di ujung detik */
    int d_tip = (x - f.sec_x) * (x - f.sec_x) + (y - f.sec_y) * (y - f.sec_y);
    if (d_tip <= 36) return pack_rgb565(225, 255, 255);

    if (hit_text_5x7(x, y, f.clock_label, 120, 74, 2)) return pack_rgb565(0, 225, 255);
    if (hit_text_5x7(x, y, f.clock_time, 120, 126, 6)) {
        int gt = ((y - 105) * 256) / 42;
        return pack_c(lerp_rgb((rgb_t){255, 255, 255}, (rgb_t){135, 235, 255}, gt));
    }
    if (hit_text_5x7(x, y, "NEMO V2", 120, 178, 2)) return pack_rgb565(130, 165, 210);
    return pack_c(bg);
}

static uint16_t shade_weather_pixel(int x, int y)
{
    int vgrad = (y * 256) / TFT_HEIGHT;
    rgb_t top_c, bot_c, acc_c;
    if (s_weather_kind == WEATHER_RAINY || s_weather_kind == WEATHER_STORM) {
        top_c = (rgb_t){10, 24, 52};
        bot_c = (rgb_t){18, 42, 78};
        acc_c = (rgb_t){95, 200, 255};
    } else if (s_weather_kind == WEATHER_CLOUDY) {
        top_c = (rgb_t){20, 32, 54};
        bot_c = (rgb_t){38, 52, 78};
        acc_c = (rgb_t){190, 220, 255};
    } else {
        top_c = (rgb_t){18, 34, 72};
        bot_c = (rgb_t){52, 34, 62};
        acc_c = (rgb_t){255, 210, 70};
    }
    rgb_t bg = lerp_rgb(top_c, bot_c, vgrad);

    /* Bingkai aksen rounded tipis */
    int d_frame = rounded_rect_dist(x, y, 120, 120, 108, 108, 28);
    if (d_frame >= -3 && d_frame <= 0) return pack_c(acc_c);

    /* Ikon cuaca full-color di bagian atas */
    if (s_weather_kind == WEATHER_SUNNY) {
        int d_sun = isqrt_fast((x - 120) * (x - 120) + (y - 66) * (y - 66));
        if (d_sun < 34) {
            bg = add_rgb(bg, (rgb_t){255, 195, 45}, ((34 - d_sun) * 140) / 34);
        }
        if (d_sun <= 18) {
            int gt = ((y - 48) * 256) / 36;
            return pack_c(lerp_rgb((rgb_t){255, 245, 140}, (rgb_t){255, 170, 30}, gt));
        }
    } else {
        /* Awan lembut berlapis */
        bool cloud = ((x - 102) * (x - 102) + (y - 72) * (y - 72) <= 225) ||
                     ((x - 120) * (x - 120) + (y - 64) * (y - 64) <= 324) ||
                     ((x - 138) * (x - 138) + (y - 72) * (y - 72) <= 225) ||
                     (x >= 98 && x <= 142 && y >= 70 && y <= 84);
        if (cloud) {
            int gt = ((y - 46) * 256) / 40;
            return pack_c(lerp_rgb((rgb_t){235, 242, 255}, (rgb_t){155, 175, 205}, gt));
        }
        if (s_weather_kind == WEATHER_RAINY || s_weather_kind == WEATHER_STORM) {
            int ry1 = 86 + (f.drop_y % 18);
            int ry2 = 86 + ((f.drop_y + 9) % 18);
            if ((abs(x - 104) <= 1 && y >= ry1 && y <= ry1 + 6) ||
                (abs(x - 120) <= 1 && y >= ry2 && y <= ry2 + 6) ||
                (abs(x - 136) <= 1 && y >= ry1 && y <= ry1 + 6)) {
                return pack_rgb565(90, 210, 255);
            }
        }
    }

    if (hit_text_5x7(x, y, f.weather_temp, 120, 126, 5)) return pack_rgb565(255, 255, 255);
    if (hit_text_5x7(x, y, f.weather_desc_up, 120, 164, 2)) return pack_c(acc_c);
    if (hit_text_5x7(x, y, f.weather_wind, 120, 190, 2)) return pack_rgb565(175, 200, 230);
    return pack_c(bg);
}

static void render_frame(void)
{
    if (!s_panel) return;
    prepare_frame_state(esp_timer_get_time() / 1000);
    for (int y0 = 0; y0 < TFT_HEIGHT; y0 += STRIP_H) {
        for (int row = 0; row < STRIP_H; row++) {
            int y = y0 + row;
            uint16_t *line = s_strip + row * TFT_WIDTH;
            if (s_mode == MODE_FACE) {
                for (int x = 0; x < TFT_WIDTH; x++) line[x] = shade_face_pixel(x, y);
            } else if (s_mode == MODE_CLOCK) {
                for (int x = 0; x < TFT_WIDTH; x++) line[x] = shade_clock_pixel(x, y);
            } else {
                for (int x = 0; x < TFT_WIDTH; x++) line[x] = shade_weather_pixel(x, y);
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

    s_weather_kind = classify_weather(s_weather_desc);
    s_dirty = true;
    render_frame();
    ESP_LOGI(TAG, "ST7789 240x240 FULL-COLOR animated renderer ready");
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
    /* Frame interval adaptif: lebih cepat saat bicara/berpikir/bermain emosi, hemat saat tidur */
    int interval_ms = s_sleeping ? 120 : (s_speaking || s_thinking ? 45 : 65);
    if ((now - s_last_frame_ms) >= interval_ms) {
        s_last_frame_ms = now;
        s_dirty = true;
    }
    if (s_dirty) {
        render_frame();
    }
}

#include "oled.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "board_i2c.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "pins.h"

static const char *TAG = "oled";
static i2c_master_dev_handle_t s_dev;
static bool s_ok;
static bool s_dirty = true;
static char s_emotion[16] = "happy";
static char s_clock[8] = "--:--";
static char s_mode[16] = "face";
static char s_weather[32] = "";
static char s_date[16] = "";
static bool s_wx_ok;
static float s_wx_temp;
static int s_wx_code;
static float s_wx_wind;
static uint8_t s_fb[128 * 64 / 8];

static int64_t s_next_blink_us;
static int64_t s_blink_until_us;
static bool s_blinking;
static int s_blink_eye; /* 0=both, 1=left only, 2=right only */
static int s_bob;
static int s_mouth;
static int64_t s_next_mouth_us;
static bool s_talking;
static oled_voice_state_t s_voice = OLED_VOICE_OFF;
static int64_t s_settle_until_us;   /* auto LISTEN after SETTLE */
static int64_t s_anticipate_until_us; /* brief widen on first speak */
static int s_zzz_phase;
static float s_pupil_x; /* -12..12 px */
static float s_pupil_y; /* -10..10 px */
static float s_pupil_tx, s_pupil_ty; /* target the visible pupil glides toward */
static float s_idle_glance_x, s_idle_glance_y;
static int64_t s_next_glance_us;
static int64_t s_glance_hold_until_us;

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

static void fb_vline(int x, int y, int h)
{
    for (int i = 0; i < h; i++) {
        fb_pixel(x, y + i, true);
    }
}

static void fb_line(int x0, int y0, int x1, int y1)
{
    int dx = abs(x1 - x0), sx = x0 < x1 ? 1 : -1;
    int dy = -abs(y1 - y0), sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    for (;;) {
        fb_pixel(x0, y0, true);
        if (x0 == x1 && y0 == y1) {
            break;
        }
        int e2 = 2 * err;
        if (e2 >= dy) {
            err += dy;
            x0 += sx;
        }
        if (e2 <= dx) {
            err += dx;
            y0 += sy;
        }
    }
}

/* 0-9 + ':' then A-Z (5x7 column bits) */
static const uint8_t FONT5x7_DIGITS[][5] = {
    {0x3E, 0x51, 0x49, 0x45, 0x3E}, {0x00, 0x42, 0x7F, 0x40, 0x00}, {0x42, 0x61, 0x51, 0x49, 0x46},
    {0x21, 0x41, 0x45, 0x4B, 0x31}, {0x18, 0x14, 0x12, 0x7F, 0x10}, {0x27, 0x45, 0x45, 0x45, 0x39},
    {0x3C, 0x4A, 0x49, 0x49, 0x30}, {0x01, 0x71, 0x09, 0x05, 0x03}, {0x36, 0x49, 0x49, 0x49, 0x36},
    {0x06, 0x49, 0x49, 0x29, 0x1E}, {0x00, 0x36, 0x36, 0x00, 0x00},
};
static const uint8_t FONT5x7_AZ[][5] = {
    {0x7E, 0x11, 0x11, 0x11, 0x7E}, /* A */
    {0x7F, 0x49, 0x49, 0x49, 0x36}, /* B */
    {0x3E, 0x41, 0x41, 0x41, 0x22}, /* C */
    {0x7F, 0x41, 0x41, 0x22, 0x1C}, /* D */
    {0x7F, 0x49, 0x49, 0x49, 0x41}, /* E */
    {0x7F, 0x09, 0x09, 0x09, 0x01}, /* F */
    {0x3E, 0x41, 0x49, 0x49, 0x7A}, /* G */
    {0x7F, 0x08, 0x08, 0x08, 0x7F}, /* H */
    {0x00, 0x41, 0x7F, 0x41, 0x00}, /* I */
    {0x20, 0x40, 0x41, 0x3F, 0x01}, /* J */
    {0x7F, 0x08, 0x14, 0x22, 0x41}, /* K */
    {0x7F, 0x40, 0x40, 0x40, 0x40}, /* L */
    {0x7F, 0x02, 0x0C, 0x02, 0x7F}, /* M */
    {0x7F, 0x04, 0x08, 0x10, 0x7F}, /* N */
    {0x3E, 0x41, 0x41, 0x41, 0x3E}, /* O */
    {0x7F, 0x09, 0x09, 0x09, 0x06}, /* P */
    {0x3E, 0x41, 0x51, 0x21, 0x5E}, /* Q */
    {0x7F, 0x09, 0x19, 0x29, 0x46}, /* R */
    {0x46, 0x49, 0x49, 0x49, 0x31}, /* S */
    {0x01, 0x01, 0x7F, 0x01, 0x01}, /* T */
    {0x3F, 0x40, 0x40, 0x40, 0x3F}, /* U */
    {0x1F, 0x20, 0x40, 0x20, 0x1F}, /* V */
    {0x3F, 0x40, 0x38, 0x40, 0x3F}, /* W */
    {0x63, 0x14, 0x08, 0x14, 0x63}, /* X */
    {0x07, 0x08, 0x70, 0x08, 0x07}, /* Y */
    {0x61, 0x51, 0x49, 0x45, 0x43}, /* Z */
};

/* . - / % ? */
static const uint8_t FONT5x7_SYM[][5] = {
    {0x00, 0x60, 0x60, 0x00, 0x00}, /* . */
    {0x08, 0x08, 0x08, 0x08, 0x08}, /* - */
    {0x20, 0x10, 0x08, 0x04, 0x02}, /* / */
    {0x23, 0x13, 0x08, 0x64, 0x62}, /* % */
    {0x02, 0x01, 0x51, 0x09, 0x06}, /* ? */
};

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
    if (c == ' ' || c == '\t') {
        return;
    }
    if (c >= 'a' && c <= 'z') {
        c = (char)(c - 'a' + 'A');
    }
    if (c >= '0' && c <= '9') {
        fb_draw_bits(x, y, FONT5x7_DIGITS[c - '0'], scale);
        return;
    }
    if (c == ':') {
        fb_draw_bits(x, y, FONT5x7_DIGITS[10], scale);
        return;
    }
    if (c >= 'A' && c <= 'Z') {
        fb_draw_bits(x, y, FONT5x7_AZ[c - 'A'], scale);
        return;
    }
    switch (c) {
    case '.':
        fb_draw_bits(x, y, FONT5x7_SYM[0], scale);
        break;
    case '-':
        fb_draw_bits(x, y, FONT5x7_SYM[1], scale);
        break;
    case '/':
        fb_draw_bits(x, y, FONT5x7_SYM[2], scale);
        break;
    case '%':
        fb_draw_bits(x, y, FONT5x7_SYM[3], scale);
        break;
    case '?':
        fb_draw_bits(x, y, FONT5x7_SYM[4], scale);
        break;
    default:
        break;
    }
}

static void fb_text(int x, int y, const char *s, int scale)
{
    while (*s) {
        fb_glyph(x, y, *s, scale);
        x += 6 * scale;
        s++;
    }
}

static void fb_text_centered(int y, const char *s, int scale)
{
    int n = (int)strlen(s);
    int w = n * 6 * scale;
    int x = (128 - w) / 2;
    if (x < 0) {
        x = 0;
    }
    fb_text(x, y, s, scale);
}

/* Soft rounded eye (full oval) sized for 128x64 / 0.96" */
static void draw_round_eye(int ix, int iy, int iw, int ih, float pupil_x, float pupil_y, bool blink)
{
    if (blink || ih <= 4) {
        fb_fill_rect(ix + 2, iy + ih / 2 - 1, iw - 4, 3, true);
        return;
    }
    fb_fill_rect(ix + 3, iy, iw - 6, ih, true);
    fb_fill_rect(ix, iy + 3, iw, ih - 6, true);
    fb_fill_rect(ix + 1, iy + 1, iw - 2, ih - 2, true);
    fb_fill_rect(ix + 2, iy + 2, iw - 4, ih - 4, true);

    int cx = ix + iw / 2;
    int cy = iy + ih / 2;
    int pw = (iw * 5) / 12; /* ~42% pupil — still full, not half-lid */
    int ph = (ih * 5) / 12;
    if (pw < 8) {
        pw = 8;
    }
    if (ph < 8) {
        ph = 8;
    }
    int px = cx + (int)lroundf(pupil_x) - pw / 2; /* round, don't truncate (no 1 px flicker) */
    int py = cy + (int)lroundf(pupil_y) - ph / 2;
    if (px < ix + 2) {
        px = ix + 2;
    }
    if (py < iy + 2) {
        py = iy + 2;
    }
    if (px + pw > ix + iw - 2) {
        px = ix + iw - 2 - pw;
    }
    if (py + ph > iy + ih - 2) {
        py = iy + ih - 2 - ph;
    }
    fb_fill_rect(px, py, pw, ph, false);
    fb_fill_rect(px + pw - 3, py + 1, 2, 2, true); /* glint */
}

static void fb_fill_circle(int cx, int cy, int r, bool on)
{
    for (int y = -r; y <= r; y++) {
        for (int x = -r; x <= r; x++) {
            if (x * x + y * y <= r * r) {
                fb_pixel(cx + x, cy + y, on);
            }
        }
    }
}

static void draw_tear(int x, int y)
{
    /* droplet: diamond + tip */
    fb_pixel(x, y, true);
    fb_fill_rect(x - 1, y + 1, 3, 2, true);
    fb_fill_rect(x - 2, y + 3, 5, 3, true);
    fb_fill_rect(x - 1, y + 6, 3, 2, true);
    fb_pixel(x, y + 8, true);
}

/* Animated falling tears from under an eye. phase 0..15 loops. */
static void draw_falling_tears(int eye_cx, int eye_bottom, int phase, int stagger)
{
    int p = (phase + stagger) % 16;
    /* drip forming at eye */
    if (p < 3) {
        fb_fill_rect(eye_cx - 1, eye_bottom, 3, 1 + p, true);
    }
    /* main tear falling */
    int fall = (p < 3) ? 0 : (p - 2) * 2;
    int ty = eye_bottom + fall;
    if (ty < 60) {
        draw_tear(eye_cx, ty);
    }
    /* second smaller tear, offset in time */
    int p2 = (phase + stagger + 8) % 16;
    if (p2 >= 4) {
        int fall2 = (p2 - 3) * 2;
        int ty2 = eye_bottom + 2 + fall2;
        if (ty2 < 62) {
            fb_pixel(eye_cx + 3, ty2, true);
            fb_fill_rect(eye_cx + 2, ty2 + 1, 3, 3, true);
            fb_pixel(eye_cx + 3, ty2 + 4, true);
        }
    }
}

/* Cute filled heart centered at (cx, cy). size ~ radius of lobes */
static void draw_heart(int cx, int cy, int size)
{
    int r = size / 2;
    if (r < 3) {
        r = 3;
    }
    fb_fill_circle(cx - r / 2 - 1, cy - r / 3, r, true);
    fb_fill_circle(cx + r / 2 + 1, cy - r / 3, r, true);
    for (int row = 0; row <= size + 2; row++) {
        int half = size + 1 - (row * (size + 1)) / (size + 2);
        if (half < 1) {
            half = 1;
        }
        fb_hline(cx - half, cy + r / 3 + row - 1, half * 2 + 1);
    }
    /* soft glint */
    fb_pixel(cx - r / 2, cy - r / 2, false);
    fb_pixel(cx - r / 2 + 1, cy - r / 2, false);
}

static void draw_blush(int x, int y)
{
    fb_hline(x, y, 8);
    fb_hline(x + 1, y + 1, 6);
    fb_hline(x + 1, y - 1, 6);
}

static void draw_dizzy_eye(int cx, int cy, int r, float angle)
{
    fb_fill_circle(cx, cy, r, true);
    int rad = r / 2;
    int px = cx + (int)(cosf(angle) * (float)rad);
    int py = cy + (int)(sinf(angle) * (float)rad);
    fb_fill_circle(px, py, 3, false);
    fb_fill_circle(cx - (int)(cosf(angle) * (float)rad), cy - (int)(sinf(angle) * (float)rad), 2, false);
    fb_pixel(px + 1, py - 1, true); /* glint */
}

static void draw_star(int x, int y)
{
    fb_pixel(x, y - 2, true);
    fb_pixel(x, y + 2, true);
    fb_pixel(x - 2, y, true);
    fb_pixel(x + 2, y, true);
    fb_pixel(x - 1, y - 1, true);
    fb_pixel(x + 1, y - 1, true);
    fb_pixel(x - 1, y + 1, true);
    fb_pixel(x + 1, y + 1, true);
}

static void draw_angry_mark(int x, int y)
{
    fb_fill_rect(x + 2, y, 3, 8, true);
    fb_fill_rect(x, y + 2, 7, 3, true);
}

static void draw_zzz(int phase)
{
    /* Staggered floating z -> Z -> Z drifting gently up-right */
    int lift = phase % 4;
    if (phase >= 0) {
        fb_glyph(96, 20 - lift, 'z', 1);
    }
    if (phase >= 2) {
        fb_glyph(104, 12 - lift, 'Z', 1);
    }
    if (phase >= 4) {
        fb_glyph(112, 3 - (lift / 2), 'Z', 2);
    }
}

/* Thick curved eyelid arc: convex_down=true gives closed U lid, false gives happy ^ arc. */
static void draw_curved_lid(int x, int y, int w, int depth, int thickness, bool convex_down)
{
    int half = w / 2;
    if (half < 1) {
        half = 1;
    }
    for (int i = 0; i < w; i++) {
        int d = i - half;
        int curve = (d * d * depth) / (half * half);
        int py = convex_down ? (y + depth - curve) : (y + curve);
        for (int t = 0; t < thickness; t++) {
            fb_pixel(x + i, py + t, true);
        }
    }
}

/* Cute winking chevron pointing inward (dir=+1 gives '>', dir=-1 gives '<'). */
static void draw_wink_eye(int x, int y, int w, int h, int dir)
{
    int cy = y + h / 2;
    int x0 = (dir > 0) ? x + 4 : x + w - 5;
    int x1 = (dir > 0) ? x + w - 4 : x + 4;
    for (int t = -1; t <= 1; t++) {
        fb_line(x0, y + 5 + t, x1, cy + t);
        fb_line(x1, cy + t, x0, y + h - 5 + t);
    }
}

static void draw_mouth_nimo(const char *e, int mx, int my, int open, bool talking)
{
    if (strcmp(e, "dizzy") == 0) {
        float t = (float)(esp_timer_get_time() / 1000) * 0.03f;
        for (int i = -8; i <= 8; i++) {
            int y = my + (int)(sinf(i * 0.8f + t) * 4.0f);
            fb_pixel(mx + i, y, true);
        }
        return;
    }
    if (strcmp(e, "laugh") == 0) {
        /* big joyful D-grin pulsing with open/talk */
        int mh = 5 + (talking ? open : (open > 0 ? 2 : 0));
        fb_fill_rect(mx - 11, my - 2, 22, mh, true);
        fb_fill_rect(mx - 9, my, 18, mh - 2, false);
        fb_hline(mx - 12, my - 2, 24);
        return;
    }
    if (strcmp(e, "bored") == 0) {
        /* periodic wide yawn, otherwise flat unimpressed line */
        int64_t cyc = (esp_timer_get_time() / 250000) % 16;
        if (cyc >= 10 && cyc <= 14) {
            int r = (cyc == 12) ? 5 : 4;
            fb_fill_circle(mx, my + 1, r, true);
            fb_fill_circle(mx, my + 1, r - 2, false);
        } else {
            fb_hline(mx - 6, my + 1, 12);
            fb_hline(mx - 6, my + 2, 12);
        }
        return;
    }
    if (strcmp(e, "shy") == 0) {
        /* cute tiny 'w' cat mouth */
        for (int i = -6; i <= 0; i++) {
            int d = i + 3;
            fb_pixel(mx + i, my + 1 - (d * d) / 4, true);
        }
        for (int i = 0; i <= 6; i++) {
            int d = i - 3;
            fb_pixel(mx + i, my + 1 - (d * d) / 4, true);
        }
        return;
    }
    if (strcmp(e, "scared") == 0) {
        /* trembling hollow oval */
        int jit = (int)((esp_timer_get_time() / 60000) % 3) - 1;
        fb_fill_rect(mx - 6 + jit, my - 2, 12, 8, true);
        fb_fill_rect(mx - 4 + jit, my, 8, 4, false);
        return;
    }
    if (strcmp(e, "cool") == 0) {
        /* confident smirk — right corner lifted */
        fb_hline(mx - 7, my + 1, 10);
        fb_hline(mx - 7, my + 2, 10);
        fb_line(mx + 3, my + 1, mx + 9, my - 3);
        fb_line(mx + 3, my + 2, mx + 9, my - 2);
        return;
    }
    if (strcmp(e, "cold") == 0) {
        /* chattering teeth + cold breath puff */
        int jit = (int)((esp_timer_get_time() / 55000) & 1) ? 1 : -1;
        fb_fill_rect(mx - 8 + jit, my - 1, 16, 6, true);
        fb_fill_rect(mx - 6 + jit, my + 1, 12, 2, false);
        for (int i = -4; i <= 4; i += 4) {
            fb_vline(mx + i + jit, my, 4);
        }
        int puff = (int)((esp_timer_get_time() / 220000) % 5);
        fb_circle(mx + 12 + puff * 2, my - 1 - puff, 2, false);
        if (puff >= 2) {
            fb_circle(mx + 16 + puff * 2, my - 3 - puff, 3, false);
        }
        return;
    }
    if (strcmp(e, "wink") == 0) {
        /* cheeky smile */
        for (int i = -7; i <= 7; i++) {
            int y = my - (i * i) / 20;
            fb_pixel(mx + i, y, true);
            fb_pixel(mx + i, y + 1, true);
        }
        return;
    }
    if (strcmp(e, "angry") == 0) {
        /* clenched snarl — wide jaw + thick teeth */
        fb_fill_rect(mx - 14, my - 3, 28, 10, true);
        fb_fill_rect(mx - 12, my - 1, 24, 6, false);
        for (int i = -10; i <= 10; i += 4) {
            fb_vline(mx + i, my - 1, 6);
        }
        /* downturned corners */
        fb_line(mx - 14, my - 2, mx - 10, my + 5);
        fb_line(mx + 14, my - 2, mx + 10, my + 5);
        return;
    }
    if (strcmp(e, "love") == 0) {
        /* sweet wide smile + tiny tongue hint when open */
        for (int i = -10; i <= 10; i++) {
            int y = my - (i * i) / 28;
            fb_pixel(mx + i, y, true);
            fb_pixel(mx + i, y + 1, true);
        }
        if (talking || open >= 1) {
            fb_fill_rect(mx - 5, my + 1, 10, 3 + open, true);
            fb_fill_rect(mx - 3, my + 2, 6, 1 + open, false);
        }
        return;
    }
    if (strcmp(e, "happy") == 0) {
        if (talking || open >= 2) {
            fb_fill_rect(mx - 8, my - 1, 16, 4 + open, true);
            fb_fill_rect(mx - 6, my, 12, 2 + open, false);
        } else {
            for (int i = -6; i <= 6; i++) {
                int y = my - (i * i) / 16;
                fb_pixel(mx + i, y, true);
            }
        }
        return;
    }
    if (strcmp(e, "sad") == 0) {
        for (int i = -6; i <= 6; i++) {
            int y = my + 2 + (i * i) / 16;
            fb_pixel(mx + i, y, true);
        }
        return;
    }
    if (strcmp(e, "surprised") == 0) {
        fb_circle(mx, my + 1, 3 + (open > 0 ? 1 : 0), false);
        return;
    }
    if (strcmp(e, "sleepy") == 0) {
        if (open <= 0) {
            fb_hline(mx - 4, my, 8);
        } else if (open == 1) {
            fb_fill_rect(mx - 5, my - 1, 10, 3, true);
            fb_fill_rect(mx - 3, my, 6, 1, false);
        } else {
            fb_fill_rect(mx - 6, my - 2, 12, 5, true);
            fb_fill_rect(mx - 4, my - 1, 8, 2, false);
        }
        return;
    }
    if (strcmp(e, "suspicious") == 0) {
        fb_hline(mx - 4, my, 8 + open);
        return;
    }
    fb_hline(mx - 4, my, 8);
}

static bool emotion_can_blink(const char *e)
{
    return strcmp(e, "sleepy") != 0 && strcmp(e, "dizzy") != 0 && strcmp(e, "angry") != 0 &&
           strcmp(e, "laugh") != 0 && strcmp(e, "cool") != 0 && strcmp(e, "wink") != 0;
}

/* Soft ear arcs / think pulse / speak bars — no blinking bottom dots. */
static void draw_voice_chrome(void)
{
    int64_t t = esp_timer_get_time();
    if (s_voice == OLED_VOICE_LISTEN) {
        int ph = (int)((t / 220000) % 3);
        for (int i = 0; i <= ph; i++) {
            /* left ear arc */
            fb_pixel(4 + i, 28 - (2 + i), true);
            fb_pixel(3 + i, 28, true);
            fb_pixel(4 + i, 28 + (2 + i), true);
            /* right ear arc */
            fb_pixel(123 - i, 28 - (2 + i), true);
            fb_pixel(124 - i, 28, true);
            fb_pixel(123 - i, 28 + (2 + i), true);
        }
    } else if (s_voice == OLED_VOICE_THINK) {
        /* slow thinking pulse between the eyes */
        int ph = (int)((t / 280000) % 3);
        fb_pixel(60 + ph, 6, true);
        fb_pixel(67 - ph, 6, true);
        if (ph == 1) {
            fb_pixel(64, 4, true);
        }
    } else if (s_voice == OLED_VOICE_SPEAK) {
        int ph = (int)((t / 90000) % 5);
        int h[5] = {2, 4, 6, 4, 2};
        h[ph % 5] += 3;
        h[(ph + 2) % 5] += 1;
        for (int i = 0; i < 5; i++) {
            fb_vline(54 + i * 5, 61 - h[i], h[i]);
        }
    }
}

static void draw_emotion_face(const char *e, bool blink)
{
    /* Layout tuned for SSD1306 128x64 (0.96") — full eyes, room for mouth */
    const int bob = s_bob;
    const int eye_w = 30, eye_h = 26;
    const int left_x = 18, right_x = 80;
    const int eye_y = 10 + bob;
    const int mx = 64, my = 50 + bob;
    float px = s_pupil_x * 0.7f;
    float py = s_pupil_y * 0.7f;
    bool anticipate = esp_timer_get_time() < s_anticipate_until_us;
    bool attentive = (s_voice == OLED_VOICE_LISTEN || s_voice == OLED_VOICE_THINK || anticipate);
    bool blink_l = blink && (s_blink_eye == 0 || s_blink_eye == 1);
    bool blink_r = blink && (s_blink_eye == 0 || s_blink_eye == 2);

    if (strcmp(e, "dizzy") == 0) {
        float ang = (float)(esp_timer_get_time() / 1000) * 0.025f;
        draw_dizzy_eye(33, 26 + bob, 13, ang);
        draw_dizzy_eye(95, 26 + bob, 13, ang + 1.0f);
        int off = (int)((esp_timer_get_time() / 80000) % 4);
        draw_star(6 - off, 4);
        draw_star(120 + off, 4);
        draw_mouth_nimo(e, mx, my, s_mouth, s_talking);
        return;
    }

    if (strcmp(e, "angry") == 0) {
        /* Fierce angled eyes — slanted inward, thick brows, glare */
        const int aw = 34, ah = 22;
        const int ly = eye_y + 4;
        const int lx = 14, rx = 80;

        /* eye whites as hard parallelograms (inner corner lower = glare) */
        for (int row = 0; row < ah; row++) {
            int inset_l = row / 3;          /* left eye: top outer → bottom inner */
            int inset_r = (ah - 1 - row) / 3;
            fb_hline(lx + inset_l, ly + row, aw - inset_l - (ah - 1 - row) / 4);
            fb_hline(rx + inset_r, ly + row, aw - inset_r - row / 4);
        }
        /* black pupils — small, inward + down (menacing stare) */
        fb_fill_rect(lx + aw - 16, ly + 8, 10, 10, false);
        fb_fill_rect(rx + 6, ly + 8, 10, 10, false);
        fb_pixel(lx + aw - 9, ly + 10, true);
        fb_pixel(rx + 12, ly + 10, true);

        /* heavy furrowed brows (thick slash) */
        for (int i = 0; i < 6; i++) {
            fb_line(lx - 2, ly - 4 + i, lx + aw + 2, ly + 4 + i);
            fb_line(rx - 2, ly + 4 + i, rx + aw + 2, ly - 4 + i);
        }
        /* brow crease between eyes */
        fb_fill_rect(58, ly - 2, 12, 3, true);
        fb_line(64, ly + 1, 64, ly + 8);

        /* rage marks */
        draw_angry_mark(lx - 11, ly - 2);
        draw_angry_mark(rx + aw - 1, ly - 2);
        draw_angry_mark(lx - 6, ly + 10);
        draw_angry_mark(rx + aw + 4, ly + 10);

        draw_mouth_nimo(e, mx, my + 2, s_mouth, s_talking);
        return;
    }

    if (strcmp(e, "sleepy") == 0) {
        /* EMO-style sleeping: thick breathing curved lids, rare drowsy peek,
         * soft blush, tiny 'o' mouth + expanding sleep bubble, and floating zZZ. */
        int64_t t_ms = esp_timer_get_time() / 1000;
        int breath = (int)((t_ms / 900) % 2); /* gentle 1 px rise/fall */
        bool drowsy_peek = ((t_ms / 400) % 22) == 20; /* brief half-open peek every ~9s */
        int ly = eye_y + 10 + breath;

        if (drowsy_peek) {
            /* brief drowsy half-open eyes */
            draw_round_eye(left_x, eye_y + 8, eye_w, 12, 0, 2, false);
            draw_round_eye(right_x, eye_y + 8, eye_w, 12, 0, 2, false);
            fb_fill_rect(left_x, eye_y + 6, eye_w, 4, false);
            fb_fill_rect(right_x, eye_y + 6, eye_w, 4, false);
            fb_hline(left_x + 2, eye_y + 10, eye_w - 4);
            fb_hline(right_x + 2, eye_y + 10, eye_w - 4);
        } else {
            /* thick smooth closed U eyelids + subtle corner lashes */
            draw_curved_lid(left_x, ly, eye_w, 7, 4, true);
            draw_curved_lid(right_x, ly, eye_w, 7, 4, true);
            fb_pixel(left_x - 2, ly + 1, true);
            fb_pixel(left_x - 1, ly + 2, true);
            fb_pixel(right_x + eye_w + 1, ly + 1, true);
            fb_pixel(right_x + eye_w, ly + 2, true);
        }

        draw_blush(8, 39 + breath);
        draw_blush(112, 39 + breath);

        /* tiny sleeping 'o' mouth + animated sleep bubble */
        fb_circle(mx, my + breath, 2, false);
        int bubble_r = 3 + (s_mouth % 3); /* expands & shrinks with snore cycle */
        int bx = mx + 7 + (bubble_r / 2);
        int by = my - 3 - (bubble_r / 2) + breath;
        fb_circle(bx, by, bubble_r, false);
        fb_pixel(bx - 1, by - 1, true); /* bubble glint */

        draw_zzz(s_zzz_phase);
        return;
    }

    if (strcmp(e, "laugh") == 0) {
        /* joyful thick ^ ^ arc eyes + blush + twinkling corner stars */
        int ly = eye_y + 5;
        draw_curved_lid(left_x, ly, eye_w, 9, 4, false);
        draw_curved_lid(right_x, ly, eye_w, 9, 4, false);
        draw_blush(8, 39 + bob);
        draw_blush(112, 39 + bob);
        int ph = (int)((esp_timer_get_time() / 180000) % 2);
        draw_star(10, 8 + ph * 2);
        draw_star(118, 10 - ph * 2);
        draw_mouth_nimo(e, mx, my, s_mouth, s_talking || s_voice == OLED_VOICE_SPEAK);
        draw_voice_chrome();
        return;
    }

    if (strcmp(e, "cool") == 0) {
        /* bold pixel sunglasses with animated diagonal glint sweep */
        int gy = eye_y + 4;
        const int gw = 38, gh = 20;
        const int glx = 14, grx = 76;
        /* bridge & temple arms */
        fb_fill_rect(glx + gw, gy + 5, grx - (glx + gw), 4, true);
        fb_fill_rect(4, gy + 5, glx - 4, 3, true);
        fb_fill_rect(grx + gw, gy + 5, 124 - (grx + gw), 3, true);
        /* left & right rounded lenses */
        fb_fill_rect(glx + 2, gy, gw - 4, gh, true);
        fb_fill_rect(glx, gy + 2, gw, gh - 4, true);
        fb_fill_rect(grx + 2, gy, gw - 4, gh, true);
        fb_fill_rect(grx, gy + 2, gw, gh - 4, true);
        /* animated dark glint diagonal sweep */
        int sweep = (int)((esp_timer_get_time() / 90000) % 28);
        if (sweep < 18) {
            for (int r = 2; r < gh - 2; r++) {
                int gx = sweep * 2 - r;
                if (gx >= 3 && gx < gw - 4) {
                    fb_pixel(glx + gx, gy + r, false);
                    fb_pixel(glx + gx + 1, gy + r, false);
                    fb_pixel(grx + gx, gy + r, false);
                    fb_pixel(grx + gx + 1, gy + r, false);
                }
            }
        }
        draw_mouth_nimo(e, mx, my, s_mouth, s_talking || s_voice == OLED_VOICE_SPEAK);
        draw_voice_chrome();
        return;
    }

    if (strcmp(e, "wink") == 0) {
        /* left eye full & bright, right eye playful '<' wink + star + blush */
        draw_round_eye(left_x, eye_y, eye_w, eye_h, px, py, false);
        draw_wink_eye(right_x, eye_y, eye_w, eye_h, -1);
        draw_blush(8, 39 + bob);
        draw_blush(112, 39 + bob);
        draw_star(118, 10 + (bob > 0 ? 1 : 0));
        draw_mouth_nimo(e, mx, my, s_mouth, s_talking || s_voice == OLED_VOICE_SPEAK);
        draw_voice_chrome();
        return;
    }

    if (strcmp(e, "scared") == 0) {
        /* wide jittering eyes with tiny pinprick pupils + sweat drop */
        int64_t t = esp_timer_get_time();
        int jx = (int)((t / 55000) % 3) - 1;
        int jy = (int)((t / 70000) % 3) - 1;
        int sx_l = left_x + jx, sx_r = right_x + jx, sy = eye_y + jy;
        int sh = eye_h + 2;
        fb_fill_rect(sx_l + 3, sy, eye_w - 6, sh, true);
        fb_fill_rect(sx_l, sy + 3, eye_w, sh - 6, true);
        fb_fill_rect(sx_r + 3, sy, eye_w - 6, sh, true);
        fb_fill_rect(sx_r, sy + 3, eye_w, sh - 6, true);
        /* tiny startled pinprick pupils */
        fb_fill_rect(sx_l + eye_w / 2 - 2, sy + sh / 2 - 2, 5, 5, false);
        fb_fill_rect(sx_r + eye_w / 2 - 2, sy + sh / 2 - 2, 5, 5, false);
        /* raised nervous brows */
        fb_line(sx_l + 2, sy - 2, sx_l + eye_w - 4, sy - 5);
        fb_line(sx_r + 4, sy - 5, sx_r + eye_w - 2, sy - 2);
        /* falling sweat drop on temple */
        int sw = (int)((t / 130000) % 8);
        draw_tear(118, 6 + sw * 2);
        draw_mouth_nimo(e, mx, my, s_mouth, s_talking || s_voice == OLED_VOICE_SPEAK);
        draw_voice_chrome();
        return;
    }

    if (strcmp(e, "cold") == 0) {
        /* shivering face + squinted eyes + frost stars + chattering breath */
        int64_t t = esp_timer_get_time();
        int shiv = ((t / 50000) & 1) ? 2 : -2;
        draw_round_eye(left_x + shiv, eye_y + 4, eye_w, 18, px, py, blink_l);
        draw_round_eye(right_x + shiv, eye_y + 4, eye_w, 18, px, py, blink_r);
        /* tense cold brows */
        for (int i = 0; i < 2; i++) {
            fb_line(left_x + shiv, eye_y + 1 + i, left_x + eye_w + shiv, eye_y + 5 + i);
            fb_line(right_x + shiv, eye_y + 5 + i, right_x + eye_w + shiv, eye_y + 1 + i);
        }
        draw_star(8, 8);
        draw_star(120, 12);
        draw_mouth_nimo(e, mx + shiv, my, s_mouth, s_talking || s_voice == OLED_VOICE_SPEAK);
        draw_voice_chrome();
        return;
    }

    if (strcmp(e, "love") == 0) {
        /* big heart eyes + blush + tiny floating hearts */
        int ey = 20 + bob;
        draw_heart(34, ey, 11);
        draw_heart(94, ey, 11);
        draw_blush(8, 40 + bob);
        draw_blush(112, 40 + bob);
        /* floating mini-hearts */
        int phase = (int)((esp_timer_get_time() / 200000) % 4);
        draw_heart(10, 8 + phase, 4);
        draw_heart(118, 10 + (3 - phase), 4);
        draw_heart(64, 4 + (phase % 2), 3);
        draw_mouth_nimo(e, mx, my - 2, s_mouth, s_talking);
        return;
    }

    /* happy / sad / surprised / suspicious / bored / shy — full round eyes */
    int h = eye_h;
    if (strcmp(e, "surprised") == 0 || anticipate) {
        h = 28;
    } else if (strcmp(e, "shy") == 0) {
        h = 22;
        px += 3.5f;
        py += 2.5f;
    } else if (attentive) {
        h = 27; /* slightly more open while listening / thinking */
    }
    /* Think: pupils drift up a touch (looking “into” the reply). */
    if (s_voice == OLED_VOICE_THINK) {
        py -= 1.5f;
    } else if (s_voice == OLED_VOICE_LISTEN) {
        py += 0.4f; /* attentive forward */
    }
    draw_round_eye(left_x, eye_y, eye_w, h, px, py, blink_l);
    draw_round_eye(right_x, eye_y, eye_w, h, px, py, blink_r);

    if (!blink_l || !blink_r) {
        if (strcmp(e, "bored") == 0) {
            /* heavy half-closed flat eyelids */
            int lid_h = h / 2 - 1;
            fb_fill_rect(left_x, eye_y, eye_w, lid_h, false);
            fb_fill_rect(right_x, eye_y, eye_w, lid_h, false);
            fb_hline(left_x, eye_y + lid_h, eye_w);
            fb_hline(left_x, eye_y + lid_h + 1, eye_w);
            fb_hline(right_x, eye_y + lid_h, eye_w);
            fb_hline(right_x, eye_y + lid_h + 1, eye_w);
        } else if (strcmp(e, "shy") == 0) {
            /* heavy rosy blush hatches on both cheeks */
            draw_blush(7, 37 + bob);
            draw_blush(113, 37 + bob);
            for (int k = 0; k < 3; k++) {
                fb_line(8 + k * 3, 41 + bob, 10 + k * 3, 38 + bob);
                fb_line(112 + k * 3, 41 + bob, 114 + k * 3, 38 + bob);
            }
        } else if (strcmp(e, "sad") == 0) {
            /* soft brow tilt only — keep eyes full */
            for (int i = 0; i < 3; i++) {
                fb_line(left_x + 2, eye_y - 2 + i, left_x + eye_w - 2, eye_y + 2 + i);
                fb_line(right_x + 2, eye_y + 2 + i, right_x + eye_w - 2, eye_y - 2 + i);
            }
            int phase = (int)((esp_timer_get_time() / 120000) % 16);
            draw_falling_tears(left_x + eye_w / 2, eye_y + h + 1, phase, 0);
            draw_falling_tears(right_x + eye_w / 2, eye_y + h + 2, phase, 5);
        } else if (strcmp(e, "suspicious") == 0 || s_voice == OLED_VOICE_THINK) {
            /* thin brow — also used as “thinking” cue */
            for (int i = 0; i < 2; i++) {
                fb_line(left_x + 2, eye_y - 1 + i, left_x + eye_w - 2, eye_y + 2 + i);
                fb_line(right_x + 2, eye_y + 2 + i, right_x + eye_w - 2, eye_y - 1 + i);
            }
        }
        /* happy: full eyes — smile is mouth only, no half-lid crop */
        if (strcmp(e, "happy") == 0 && s_voice == OLED_VOICE_OFF) {
            draw_blush(10, 38 + bob);
            draw_blush(110, 38 + bob);
        } else if (strcmp(e, "surprised") == 0 || anticipate) {
            /* raised brows */
            fb_hline(left_x + 4, eye_y - 3, eye_w - 8);
            fb_hline(right_x + 4, eye_y - 3, eye_w - 8);
        } else if (attentive && strcmp(e, "happy") == 0) {
            draw_blush(10, 38 + bob);
            draw_blush(110, 38 + bob);
        }
    }

    bool mouth_talk = s_talking || s_voice == OLED_VOICE_SPEAK;
    draw_mouth_nimo(e, mx, my, s_mouth, mouth_talk);
    draw_voice_chrome();
}

/* ---- info screens: clock + weather -------------------------------------------------- */

static void draw_corner_brackets(void)
{
    const int L = 7;
    fb_hline(0, 0, L);
    fb_vline(0, 0, L);
    fb_hline(127 - L + 1, 0, L);
    fb_vline(127, 0, L);
    fb_hline(0, 63, L);
    fb_vline(0, 63 - L + 1, L);
    fb_hline(127 - L + 1, 63, L);
    fb_vline(127, 63 - L + 1, L);
}

static void fb_dotted_hline(int x, int y, int w)
{
    for (int i = 0; i < w; i += 3) {
        fb_pixel(x + i, y, true);
        fb_pixel(x + i + 1, y, true);
    }
}

static void draw_clock_big(void)
{
    int64_t ph = esp_timer_get_time() / 500000; /* colon blinks once per second */
    char t[8];
    snprintf(t, sizeof(t), "%s", s_clock);
    if ((ph & 1) && t[2] == ':') {
        t[2] = ' ';
    }
    const int scale = 4; /* 5 chars x 24 px = 120 px wide, 28 px tall */
    int w = (int)strlen(t) * 6 * scale - scale;
    fb_text((128 - w) / 2, 10, t, scale);

    fb_dotted_hline(10, 43, 108);
    if (s_date[0]) {
        int dw = (int)strlen(s_date) * 12 - 2;
        fb_text((128 - dw) / 2, 47, s_date, 2);
    }
    draw_corner_brackets();
}

/* Cloud silhouette ~31 x 21 px centred on (cx, cy). grow > 0 + on=false erases a halo. */
static void cloud_shape(int cx, int cy, int grow, bool on)
{
    fb_fill_circle(cx - 9, cy + 3, 6 + grow, on);
    fb_fill_circle(cx - 1, cy - 2, 9 + grow, on);
    fb_fill_circle(cx + 9, cy + 3, 7 + grow, on);
    fb_fill_rect(cx - 9 - grow, cy + 3, 19 + 2 * grow, 8 + grow, on);
}

static void draw_sun(int cx, int cy, int r, int ph)
{
    fb_fill_circle(cx, cy, r, true);
    for (int i = 0; i < 8; i++) {
        float a = (float)i * 0.785398f + (float)ph * 0.06f; /* slowly rotating rays */
        int r1 = r + 3;
        int r2 = r + 6 + ((i + ph / 3) & 1);               /* rays "twinkle" */
        fb_line(cx + (int)(cosf(a) * (float)r1), cy + (int)(sinf(a) * (float)r1),
                cx + (int)(cosf(a) * (float)r2), cy + (int)(sinf(a) * (float)r2));
    }
}

/* Animated weather icon for a WMO weather code, centred on (cx, cy), ~40 px square. */
static void draw_weather_icon(int code, int cx, int cy, int ph)
{
    int drift = ((ph / 6) % 4 == 1) ? 1 : (((ph / 6) % 4 == 3) ? -1 : 0);

    if (code == 0) {
        draw_sun(cx, cy, 8, ph);
    } else if (code == 1 || code == 2) { /* sun peeking from behind a cloud */
        draw_sun(cx - 7, cy - 6, 6, ph);
        cloud_shape(cx + 4 + drift, cy + 5, 2, false);
        cloud_shape(cx + 4 + drift, cy + 5, 0, true);
    } else if (code == 3) { /* overcast: two clouds */
        cloud_shape(cx + 7, cy - 6, -2, true);
        cloud_shape(cx - 2 + drift, cy + 2, 2, false);
        cloud_shape(cx - 2 + drift, cy + 2, 0, true);
    } else if (code == 45 || code == 48) { /* fog */
        cloud_shape(cx, cy - 8, 0, true);
        for (int i = 0; i < 3; i++) {
            int off = ((ph / 3) + i * 4) % 8 - 4;
            fb_hline(cx - 14 + off, cy + 6 + i * 5, 22);
        }
    } else if ((code >= 51 && code <= 67) || (code >= 80 && code <= 82)) { /* rain */
        cloud_shape(cx, cy - 8, 0, true);
        for (int i = 0; i < 3; i++) {
            int x = cx - 9 + i * 9;
            int y = cy + 5 + ((ph * 2 + i * 5) % 14);
            fb_line(x, y, x - 2, y + 4);
        }
    } else if ((code >= 71 && code <= 77) || code == 85 || code == 86) { /* snow */
        cloud_shape(cx, cy - 8, 0, true);
        for (int i = 0; i < 4; i++) {
            int x = cx - 12 + i * 8 + (((ph / 2) + i) % 3) - 1;
            int y = cy + 5 + ((ph + i * 4) % 14);
            fb_fill_rect(x, y, 2, 2, true);
        }
    } else if (code >= 95) { /* thunderstorm */
        cloud_shape(cx, cy - 8, 0, true);
        if ((ph / 2) % 3 != 0) {
            for (int k = 0; k < 2; k++) {
                fb_line(cx + 4 + k, cy + 3, cx - 2 + k, cy + 12);
                fb_line(cx - 2 + k, cy + 12, cx + 3 + k, cy + 12);
                fb_line(cx + 3 + k, cy + 12, cx - 1 + k, cy + 20);
            }
        }
    } else {
        cloud_shape(cx, cy, 0, true);
        fb_text(cx - 2, cy - 2, "?", 1);
    }
}

static const char *weather_desc(int code)
{
    if (code == 0) {
        return "CERAH";
    }
    if (code == 1 || code == 2) {
        return "AGAK BERAWAN";
    }
    if (code == 3) {
        return "BERAWAN";
    }
    if (code == 45 || code == 48) {
        return "BERKABUT";
    }
    if (code >= 51 && code <= 57) {
        return "GERIMIS";
    }
    if ((code >= 61 && code <= 67) || (code >= 80 && code <= 82)) {
        return "HUJAN";
    }
    if ((code >= 71 && code <= 77) || code == 85 || code == 86) {
        return "SALJU";
    }
    if (code >= 95) {
        return "BADAI PETIR";
    }
    return "CUACA";
}

static void draw_weather(void)
{
    /* tap-mode info screen: time + date on top, animated icon + temperature below */
    int ph = (int)(esp_timer_get_time() / 150000);

    fb_text(2, 2, s_clock, 2);
    if (s_date[0]) {
        int dw = (int)strlen(s_date) * 6 - 1;
        fb_text(126 - dw, 5, s_date, 1);
    }
    fb_dotted_hline(0, 19, 128);

    if (!s_wx_ok) {
        /* waiting for the first weather push from the server */
        draw_weather_icon(3, 24, 41, ph);
        fb_text(52, 28, "CUACA", 2);
        char dots[12] = "MEMUAT";
        int n = ph / 4 % 4;
        for (int i = 0; i < n; i++) {
            strcat(dots, ".");
        }
        fb_text(52, 48, dots, 1);
        return;
    }

    draw_weather_icon(s_wx_code, 24, 41, ph);

    /* temperature with one decimal: "25" big, ".7" smaller (e.g. 25.7 C) */
    int t10 = (int)lroundf(s_wx_temp * 10.0f);
    int a10 = t10 < 0 ? -t10 : t10;
    char tb[16];
    snprintf(tb, sizeof(tb), "%s%d", t10 < 0 ? "-" : "", a10 / 10);
    int len = (int)strlen(tb);
    const int x0 = 46;
    fb_text(x0, 24, tb, 3);
    int dx = x0 + len * 18;
    int csc = 3;
    if (len <= 2) { /* room for the decimal part */
        char fr[8];
        snprintf(fr, sizeof(fr), ".%d", a10 % 10);
        fb_text(dx, 31, fr, 2); /* bottom-aligned with the big digits */
        dx += 22;
        csc = 2;
    }
    fb_circle(dx + 2, 26, 2, false); /* degree sign */
    fb_text(dx + 7, 24, "C", csc);

    fb_text(46, 48, weather_desc(s_wx_code), 1);
    char wb[24];
    snprintf(wb, sizeof(wb), "%d KM/H", (int)lroundf(s_wx_wind));
    fb_text(46, 57, wb, 1);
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
            ESP_LOGW(TAG, "flush page %d: %s — recovering I2C", page, esp_err_to_name(err));
            board_i2c_bus_recover();
            return err; /* keep s_dirty so we retry later; don't hammer a stuck bus */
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
    }
    if (oled_flush() == ESP_OK) {
        s_dirty = false;
    }
}

static void schedule_next_blink(int64_t now)
{
    /* Varied cadence + occasional one-eye blink (Emo-like asymmetry). */
    int span = 1800 + (int)((now / 1000) % 4200);
    s_next_blink_us = now + (int64_t)span * 1000;
    int r = (int)((now / 7000) % 5);
    if (r == 0) {
        s_blink_eye = 1;
    } else if (r == 1) {
        s_blink_eye = 2;
    } else {
        s_blink_eye = 0;
    }
}

void oled_init(void)
{
    if (board_i2c_init() != ESP_OK) {
        ESP_LOGW(TAG, "I2C missing — OLED disabled");
        return;
    }
    if (board_i2c_add_device(OLED_I2C_ADDR, &s_dev) != ESP_OK) {
        return;
    }
    const uint8_t init[] = {
        0xAE, 0xD5, 0x80, 0xA8, 0x3F, 0xD3, 0x00, 0x40, 0x8D, 0x14, 0x20, 0x00,
        0xA1, 0xC8, 0xDA, 0x12, 0x81, 0xCF, 0xD9, 0xF1, 0xDB, 0x40, 0xA4, 0xA6, 0xAF,
    };
    for (size_t i = 0; i < sizeof(init); i++) {
        if (oled_cmd(init[i]) != ESP_OK) {
            ESP_LOGW(TAG, "SSD1306 not found");
            return;
        }
    }
    s_ok = true;
    int64_t now = esp_timer_get_time();
    schedule_next_blink(now);
    s_next_mouth_us = now + 400000;
    ESP_LOGI(TAG, "OLED NIMO-style faces ready");
    s_dirty = true;
}

static void splash_delay(int ms)
{
    vTaskDelay(pdMS_TO_TICKS(ms));
}

static void splash_draw_nemo_at(int x, int y, int scale)
{
    fb_text(x, y, "NEMO", scale);
}

void oled_show_boot_splash(void)
{
    if (!s_ok) {
        return;
    }
    ESP_LOGI(TAG, "boot splash: WELCOME then animated NEMO");

    /* Phase 1 — WELCOME alone (typewriter) */
    const char *welcome = "WELCOME";
    char buf[12];
    memset(buf, 0, sizeof(buf));
    for (int i = 0; welcome[i]; i++) {
        buf[i] = welcome[i];
        fb_clear();
        fb_text_centered(26, buf, 2);
        oled_flush();
        splash_delay(90);
    }
    splash_delay(700);

    /* wipe WELCOME away */
    for (int wipe = 0; wipe < 64; wipe += 4) {
        fb_fill_rect(0, wipe, 128, 4, false);
        oled_flush();
        splash_delay(16);
    }

    /* Phase 2 — NEMO slides in with speed lines */
    const int scale = 3;
    const int tw = 4 * 6 * scale;
    const int ty = 22;
    const int target_x = (128 - tw) / 2;

    for (int step = 0; step <= 20; step++) {
        float t = (float)step / 20.0f;
        float ease = 1.0f - (1.0f - t) * (1.0f - t);
        int x = 128 - (int)(ease * (float)(128 - target_x));
        fb_clear();
        if (step > 3 && step < 18) {
            splash_draw_nemo_at(x + 12, ty, scale); /* ghost trail */
        }
        splash_draw_nemo_at(x, ty, scale);
        for (int s = 0; s < 3; s++) {
            fb_hline(x - 20 - s * 8, ty + 5 + s * 5, 12 + s * 2);
        }
        oled_flush();
        splash_delay(28);
    }

    /* bounce settle */
    const int bounces[] = {5, -3, 2, -1, 0};
    for (size_t i = 0; i < sizeof(bounces) / sizeof(bounces[0]); i++) {
        fb_clear();
        splash_draw_nemo_at(target_x, ty + bounces[i], scale);
        oled_flush();
        splash_delay(55);
    }

    /* sparkle pulse */
    for (int pulse = 0; pulse < 3; pulse++) {
        fb_clear();
        splash_draw_nemo_at(target_x, ty, scale);
        int ox = (pulse * 7) % 11;
        draw_star(target_x - 6 + ox, ty - 4);
        draw_star(target_x + tw + 2 - ox, ty + 4);
        draw_star(64, ty + 26 + (pulse % 2));
        oled_flush();
        splash_delay(120);
        fb_clear();
        splash_draw_nemo_at(target_x, ty, scale);
        oled_flush();
        splash_delay(80);
    }

    /* final hold */
    fb_clear();
    splash_draw_nemo_at(target_x, ty, scale);
    for (int i = -8; i <= 8; i++) {
        int y = 56 - (i * i) / 20;
        fb_pixel(64 + i, y, true);
        fb_pixel(64 + i, y + 1, true);
    }
    oled_flush();
    splash_delay(900);

    s_dirty = false;
}

void oled_set_emotion(const char *emotion)
{
    if (!emotion) {
        return;
    }
    bool changed = strcmp(s_emotion, emotion) != 0;
    snprintf(s_emotion, sizeof(s_emotion), "%s", emotion);
    /* Soft morph cue: quick both-eye blink when emotion changes. */
    if (changed && emotion_can_blink(s_emotion)) {
        s_blinking = true;
        s_blink_eye = 0;
        s_blink_until_us = esp_timer_get_time() + 120000;
    } else {
        s_blinking = false;
    }
    /* Always show face when emotion changes — otherwise weather/clock hides it */
    if (strcmp(s_mode, "face") != 0) {
        snprintf(s_mode, sizeof(s_mode), "%s", "face");
    }
    s_dirty = true;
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

void oled_set_date(const char *text)
{
    if (!text) {
        return;
    }
    snprintf(s_date, sizeof(s_date), "%s", text);
    s_dirty = true;
}

void oled_set_weather(float temp_c, int code, float wind_kmh)
{
    s_wx_temp = temp_c;
    s_wx_code = code;
    s_wx_wind = wind_kmh;
    s_wx_ok = true;
    s_dirty = true;
    ESP_LOGI(TAG, "weather: %.1fC code=%d wind=%.0f", (double)temp_c, code, (double)wind_kmh);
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

void oled_set_voice_state(oled_voice_state_t st)
{
    if (s_voice == st) {
        return;
    }
    /* Late settle after we already returned to listen — ignore. */
    if (st == OLED_VOICE_SETTLE && s_voice == OLED_VOICE_LISTEN) {
        return;
    }
    oled_voice_state_t prev = s_voice;
    int64_t now = esp_timer_get_time();
    s_voice = st;
    s_talking = (st == OLED_VOICE_SPEAK);
    if (st != OLED_VOICE_SPEAK) {
        s_mouth = 0;
    }
    /* Anticipation: eyes widen just as Nemo starts talking. */
    if (st == OLED_VOICE_SPEAK && prev != OLED_VOICE_SPEAK) {
        s_anticipate_until_us = now + 200000;
    }
    if (st == OLED_VOICE_SETTLE) {
        s_settle_until_us = now + 450000;
        s_talking = false;
        s_mouth = 1; /* soft smile settle */
    } else {
        s_settle_until_us = 0;
    }
    if (st != OLED_VOICE_OFF && strcmp(s_mode, "face") != 0) {
        snprintf(s_mode, sizeof(s_mode), "%s", "face");
    }
    s_dirty = true;
}

oled_voice_state_t oled_get_voice_state(void)
{
    return s_voice;
}

void oled_nudge_presence(void)
{
    if (!s_ok || strcmp(s_mode, "face") != 0) {
        return;
    }
    if (s_voice != OLED_VOICE_OFF) {
        return;
    }
    if (strcmp(s_emotion, "sleepy") == 0 || strcmp(s_emotion, "dizzy") == 0 ||
        strcmp(s_emotion, "angry") == 0) {
        return;
    }
    int64_t now = esp_timer_get_time();
    /* Look toward the user-ish center-left, hold briefly, then resume wander. */
    s_idle_glance_x = -3.5f + (float)((now / 13000) % 7);
    s_idle_glance_y = -1.0f + (float)((now / 17000) % 3);
    s_pupil_tx = s_idle_glance_x;
    s_pupil_ty = s_idle_glance_y;
    s_glance_hold_until_us = now + 900000;
    s_next_glance_us = now + 2400000;
    s_bob = 1;
    s_dirty = true;
}

void oled_set_pupil(float x, float y)
{
    /* map roughly like NIMO ±12 / ±10 */
    if (x < -12) {
        x = -12;
    }
    if (x > 12) {
        x = 12;
    }
    if (y < -10) {
        y = -10;
    }
    if (y > 10) {
        y = 10;
    }
    /* Only set the TARGET; oled_tick() glides the visible pupil toward it. */
    s_pupil_tx = x;
    s_pupil_ty = y;
}

/* Ease the visible pupil toward its target (call once per oled_tick). */
static void pupil_ease(void)
{
    float ex = s_pupil_tx - s_pupil_x;
    float ey = s_pupil_ty - s_pupil_y;
    if (fabsf(ex) < 0.05f && fabsf(ey) < 0.05f) {
        return;
    }
    long old_x = lroundf(s_pupil_x * 0.7f), old_y = lroundf(s_pupil_y * 0.7f);
    /* Snap-follow tilt: ~1–2 ticks to land (was 0.3 → felt laggy vs IMU). */
    float step = 0.78f;
    float dist = fabsf(ex) + fabsf(ey);
    if (dist > 6.0f) {
        step = 0.92f; /* big gaze jumps catch up in one frame */
    }
    s_pupil_x += ex * step;
    s_pupil_y += ey * step;
    if (lroundf(s_pupil_x * 0.7f) != old_x || lroundf(s_pupil_y * 0.7f) != old_y) {
        s_dirty = true; /* redraw only when the drawn pixel position actually changes */
    }
}

void oled_tick(void)
{
    if (!s_ok) {
        return;
    }
    if (strcmp(s_mode, "face") != 0) {
        /* info screens animate: weather icon ~7 fps, blinking clock colon 2 Hz */
        static int64_t next_anim;
        int64_t t = esp_timer_get_time();
        if (t >= next_anim) {
            s_dirty = true;
            next_anim = t + (strcmp(s_mode, "weather") == 0 ? 140000 : 500000);
        }
        if (s_dirty) {
            oled_render();
        }
        return;
    }

    int64_t now = esp_timer_get_time();

    /* SETTLE is brief — then back to listening so the ritual feels finished. */
    if (s_voice == OLED_VOICE_SETTLE && s_settle_until_us > 0 && now >= s_settle_until_us) {
        s_settle_until_us = 0;
        s_voice = OLED_VOICE_LISTEN;
        s_talking = false;
        s_mouth = 0;
        s_dirty = true;
    }

    /* Idle glance: wander when not held by presence nudge or strong tilt target. */
    if (s_voice == OLED_VOICE_OFF) {
        if (now < s_glance_hold_until_us) {
            s_pupil_tx = s_idle_glance_x;
            s_pupil_ty = s_idle_glance_y;
        } else if (fabsf(s_pupil_tx) < 0.4f && fabsf(s_pupil_ty) < 0.4f) {
            if (s_next_glance_us == 0 || now >= s_next_glance_us) {
                s_idle_glance_x = (float)((now / 1000) % 17) - 8.0f;
                s_idle_glance_y = (float)((now / 1700) % 11) - 5.0f;
                s_next_glance_us = now + 1600000 + (now % 2800000);
                s_glance_hold_until_us = now + 700000 + (now % 500000);
            }
            s_pupil_tx = s_idle_glance_x;
            s_pupil_ty = s_idle_glance_y;
        }
    } else if (s_voice == OLED_VOICE_THINK) {
        /* soft upward drift while thinking */
        s_pupil_tx *= 0.85f;
        s_pupil_ty = -2.5f;
    }
    pupil_ease();
    bool sleepy = strcmp(s_emotion, "sleepy") == 0;
    bool dizzy = strcmp(s_emotion, "dizzy") == 0;
    bool love = strcmp(s_emotion, "love") == 0;
    bool sad = strcmp(s_emotion, "sad") == 0;
    bool happy = strcmp(s_emotion, "happy") == 0;
    bool anim_em = dizzy || love || sad || sleepy ||
                   strcmp(s_emotion, "laugh") == 0 || strcmp(s_emotion, "scared") == 0 ||
                   strcmp(s_emotion, "cool") == 0 || strcmp(s_emotion, "cold") == 0 ||
                   strcmp(s_emotion, "bored") == 0 || strcmp(s_emotion, "wink") == 0;

    static int64_t next_bob;
    if (now >= next_bob) {
        s_bob = (s_bob == 0) ? 1 : (s_bob == 1 ? -1 : 0);
        int64_t period = 1200000;
        if (sleepy || dizzy || love || sad || strcmp(s_emotion, "laugh") == 0) {
            period = 500000;
        } else if (s_voice == OLED_VOICE_LISTEN || s_voice == OLED_VOICE_THINK) {
            period = 850000;
        } else if (s_voice == OLED_VOICE_SPEAK) {
            period = 700000;
        } else if (happy) {
            period = 1000000;
        }
        next_bob = now + period;
        s_dirty = true;
    }

    /* Animated faces need refresh, but NOT every 50ms tick — full SSD1306 flush
     * on a shared I2C bus was causing hardware timeouts. Cap via next_face_us below. */
    if (anim_em || s_voice != OLED_VOICE_OFF || now < s_anticipate_until_us) {
        s_dirty = true;
    }
    (void)happy;

    if (now >= s_next_mouth_us) {
        if (sleepy) {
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
        } else if (s_talking || s_voice == OLED_VOICE_SPEAK) {
            s_mouth = (s_mouth % 3) + 1;
            s_next_mouth_us = now + 120000;
        } else if (s_voice == OLED_VOICE_THINK) {
            s_mouth = 0; /* closed / thoughtful */
            s_next_mouth_us = now + 400000;
        } else if (s_voice == OLED_VOICE_LISTEN) {
            /* slight expectant mouth while listening */
            s_mouth = (s_mouth == 0) ? 1 : 0;
            s_next_mouth_us = now + 420000;
        } else if (s_voice == OLED_VOICE_SETTLE) {
            s_mouth = 1;
            s_next_mouth_us = now + 300000;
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

    if (emotion_can_blink(s_emotion) && s_voice != OLED_VOICE_SPEAK) {
        if (!s_blinking && now >= s_next_blink_us) {
            s_blinking = true;
            s_blink_until_us = now + (s_blink_eye == 0 ? 130000 : 100000);
            s_dirty = true;
        } else if (s_blinking && now >= s_blink_until_us) {
            s_blinking = false;
            schedule_next_blink(now);
            s_dirty = true;
        }
    }

    /* ~15 fps face cap — enough for snappy pupils without flooding shared I2C. */
    static int64_t next_face_us;
    if (s_dirty && now >= next_face_us) {
        oled_render();
        next_face_us = now + 66000;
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

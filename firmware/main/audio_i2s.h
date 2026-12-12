#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

void audio_init(void);
bool audio_ok(void);
void audio_set_capture_enabled(bool on);
bool audio_capture_enabled(void);

/* Non-blocking: queue PCM 16-bit LE mono @ 24 kHz for speaker */
void audio_play_pcm(const uint8_t *data, size_t len);

/* Called from mic task / app — fills buf with 16 kHz mono PCM; returns bytes */
int audio_read_mic(int16_t *buf, int max_samples);

/* True while the speaker has queued/playing audio (plus a short tail). */
bool audio_playback_active(void);

/* Drop all queued PCM immediately (barge-in / session end). */
void audio_flush(void);

/* Diagnostics: last i2s_channel_read result (0 = ESP_OK) and whether the mic channel is up. */
int audio_last_mic_error(void);
bool audio_mic_ready(void);

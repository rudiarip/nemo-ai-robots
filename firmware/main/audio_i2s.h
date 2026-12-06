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

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Shared full-duplex I2S @ 16 kHz (INMP441 mic + MAX98357 amp) */
void audio_v2_init(void);
bool audio_v2_ok(void);
void audio_v2_set_capture_enabled(bool on);
bool audio_v2_capture_enabled(void);

/* Non-blocking: queue PCM16 LE mono @ 16 kHz for speaker */
void audio_v2_play_pcm(const uint8_t *data, size_t len);

/* Read PCM16 LE mono @ 16 kHz from INMP441 mic; returns number of samples */
int audio_v2_read_mic(int16_t *buf, int max_samples);

bool audio_v2_playback_active(void);
void audio_v2_flush(void);

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NEZU_AUDIO_SAMPLE_RATE  16000
#define NEZU_AUDIO_CHUNK_FRAMES 320 /* 20 ms at 16 kHz */
#define NEZU_AUDIO_CHUNK_BYTES  (NEZU_AUDIO_CHUNK_FRAMES * sizeof(int16_t))

esp_err_t nezu_audio_init(void);
esp_err_t nezu_audio_set_volume(int percent);
int nezu_audio_get_volume(void);
esp_err_t nezu_audio_set_mute(bool mute);

/* Play 16kHz 16-bit mono PCM (upconverted to stereo for ES8311) */
esp_err_t nezu_audio_play_mono_pcm(const int16_t *pcm, size_t samples);

/* Record 16kHz 16-bit mono PCM (downmixed from ES7210 dual-mic stereo) */
esp_err_t nezu_audio_record_mono_pcm(int16_t *out_pcm, size_t samples);

#ifdef __cplusplus
}
#endif

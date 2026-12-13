#include "nezu_audio.h"
#include <string.h>
#include "esp_log.h"
#include "esp_codec_dev.h"
#include "bsp/esp-bsp.h"

#define TAG "nezu_audio"

static esp_codec_dev_handle_t s_spk = NULL;
static esp_codec_dev_handle_t s_mic = NULL;
static int s_volume = 70;
static int16_t s_stereo_buf[NEZU_AUDIO_CHUNK_FRAMES * 2];

esp_err_t nezu_audio_init(void)
{
    s_spk = bsp_audio_codec_speaker_init();
    s_mic = bsp_audio_codec_microphone_init();

    esp_codec_dev_sample_info_t fs = {
        .sample_rate = NEZU_AUDIO_SAMPLE_RATE,
        .channel = 2,
        .bits_per_sample = 16,
    };

    if (s_spk) {
        esp_codec_dev_set_out_vol(s_spk, s_volume);
        esp_codec_dev_open(s_spk, &fs);
        ESP_LOGI(TAG, "ES8311 speaker codec ready (vol=%d)", s_volume);
    } else {
        ESP_LOGW(TAG, "Speaker codec unavailable");
    }

    if (s_mic) {
        esp_codec_dev_set_in_gain(s_mic, 24.0f);
        esp_codec_dev_open(s_mic, &fs);
        ESP_LOGI(TAG, "ES7210 dual-mic ADC ready");
    } else {
        ESP_LOGW(TAG, "Microphone codec unavailable");
    }

    return (s_spk || s_mic) ? ESP_OK : ESP_FAIL;
}

esp_err_t nezu_audio_set_volume(int percent)
{
    if (percent < 0) percent = 0;
    if (percent > 100) percent = 100;
    s_volume = percent;
    if (!s_spk) return ESP_ERR_INVALID_STATE;
    return esp_codec_dev_set_out_vol(s_spk, s_volume);
}

int nezu_audio_get_volume(void)
{
    return s_volume;
}

esp_err_t nezu_audio_set_mute(bool mute)
{
    if (!s_spk) return ESP_ERR_INVALID_STATE;
    esp_err_t err = esp_codec_dev_set_out_mute(s_spk, mute);
    if (!mute && err == ESP_OK) {
        esp_codec_dev_set_out_vol(s_spk, s_volume);
    }
    return err;
}

esp_err_t nezu_audio_play_mono_pcm(const int16_t *pcm, size_t samples)
{
    if (!s_spk || !pcm || samples == 0) return ESP_ERR_INVALID_STATE;

    size_t offset = 0;
    while (offset < samples) {
        size_t chunk = samples - offset;
        if (chunk > NEZU_AUDIO_CHUNK_FRAMES) chunk = NEZU_AUDIO_CHUNK_FRAMES;
        for (size_t i = 0; i < chunk; i++) {
            int16_t s = pcm[offset + i];
            s_stereo_buf[i * 2] = s;
            s_stereo_buf[i * 2 + 1] = s;
        }
        esp_err_t err = esp_codec_dev_write(s_spk, s_stereo_buf, chunk * 2 * sizeof(int16_t));
        if (err != ESP_OK) return err;
        offset += chunk;
    }
    return ESP_OK;
}

esp_err_t nezu_audio_record_mono_pcm(int16_t *out_pcm, size_t samples)
{
    if (!s_mic || !out_pcm || samples == 0) return ESP_ERR_INVALID_STATE;

    size_t offset = 0;
    while (offset < samples) {
        size_t chunk = samples - offset;
        if (chunk > NEZU_AUDIO_CHUNK_FRAMES) chunk = NEZU_AUDIO_CHUNK_FRAMES;
        esp_err_t err = esp_codec_dev_read(s_mic, s_stereo_buf, chunk * 2 * sizeof(int16_t));
        if (err != ESP_OK) return err;
        for (size_t i = 0; i < chunk; i++) {
            int32_t avg = ((int32_t)s_stereo_buf[i * 2] + (int32_t)s_stereo_buf[i * 2 + 1]) / 2;
            out_pcm[offset + i] = (int16_t)avg;
        }
        offset += chunk;
    }
    return ESP_OK;
}

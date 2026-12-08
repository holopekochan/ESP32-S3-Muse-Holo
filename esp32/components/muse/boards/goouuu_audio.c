/* SPDX-License-Identifier: Apache-2.0 */
/* GOOUUU CAM carrier v2.0: separate Philips I2S buses can play and record concurrently.
 * The vendor bread-compact-wifi-s3cam profile and NoAudioCodecSimplex select
 * 32-bit left slots, a 16 kHz microphone and a 24 kHz speaker. */
#include "goouuu_audio.h"
#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif
#if CONFIG_MUSE_GOOUUU_STAGE_DIAGNOSTICS
#include "goouuu_diag.h"
#endif

#include <math.h>
#include <stdatomic.h>
#include <stdint.h>
#include <string.h>
#include "driver/i2s_std.h"
#if CONFIG_MUSE_GOOUUU_PAUSE_LCD_DURING_AUDIO || CONFIG_MUSE_GOOUUU_CAMERA
#include "esp_timer.h"
#endif
#if CONFIG_MUSE_GOOUUU_CAMERA
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#endif
#include "muse_audio.h"
#include "muse_settings.h"
#include "spotpear_pcm.h"  /* Existing streaming 16 kHz -> 24 kHz interpolator. */

enum {
    SPEAKER_RATE = 24000, BLOCK_FRAMES = 96, IO_TIMEOUT_MS = 200,
    TX_DMA_BUFFERS = 6, TX_DMA_FRAMES = 240,
    SPEAKER_DRAIN_MS = TX_DMA_BUFFERS * TX_DMA_FRAMES * 1000 / SPEAKER_RATE + 15,
};
_Static_assert(MUSE_AUDIO_RATE == 16000, "Speaker conversion expects 16 kHz Muse PCM");

static i2s_chan_handle_t s_tx, s_rx;
static bool s_tx_on, s_rx_on;
static spotpear_resampler_t s_resampler;
static atomic_int s_mic_gain_q16 = 65536;
static float s_dc_prev_x, s_dc_prev_y;
static float s_highpass_z1, s_highpass_z2;
static bool s_dc_init;

#if CONFIG_MUSE_GOOUUU_CAMERA
static atomic_bool s_camera_quiet;
static atomic_uint s_speaker_writes;

esp_err_t goouuu_speaker_quiet_begin(void)
{
    if (atomic_exchange(&s_camera_quiet, true)) return ESP_ERR_INVALID_STATE;

    /* A block already admitted may be blocked inside I2S. New blocks send silence. */
    const int64_t deadline = esp_timer_get_time() + (IO_TIMEOUT_MS + 20) * 1000;
    while (atomic_load(&s_speaker_writes)) {
        if (esp_timer_get_time() >= deadline) {
            atomic_store(&s_camera_quiet, false);
            return ESP_ERR_TIMEOUT;
        }
        vTaskDelay(1);
    }
    const int64_t drained = esp_timer_get_time() + SPEAKER_DRAIN_MS * 1000;
    while (esp_timer_get_time() < drained) vTaskDelay(1);
    return ESP_OK;
}

void goouuu_speaker_quiet_end(void)
{
    atomic_store(&s_camera_quiet, false);
}

/* IDF stops clocks on disable but retains the DMA buffers. A codec reopen
 * during capture must not restart a previously audible buffer. */
static esp_err_t clear_stopped_speaker(void)
{
    static const int32_t silence[TX_DMA_FRAMES];
    for (unsigned i = 0; i < TX_DMA_BUFFERS; ++i) {
        size_t written;
        esp_err_t err = i2s_channel_preload_data(s_tx, silence, sizeof(silence), &written);
        if (err != ESP_OK) return err;
        if (written < sizeof(silence)) break;  /* Ring is full of preloaded silence. */
    }
    return ESP_OK;
}
#endif

#if CONFIG_MUSE_GOOUUU_PAUSE_LCD_DURING_AUDIO
static atomic_uint s_playback_until_ms;

static void note_playback(void)
{
    uint32_t next = (uint32_t)(esp_timer_get_time() / 1000) + SPEAKER_DRAIN_MS;
    atomic_store(&s_playback_until_ms, next ? next : 1);
}

bool goouuu_speaker_playback_active(void)
{
    unsigned until = atomic_load(&s_playback_until_ms);
    if (!until) return false;
    uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
    if ((int32_t)(until - now) > 0) return true;
    /* An audio write may have arrived while we checked the expired window. */
    return !atomic_compare_exchange_strong(&s_playback_until_ms, &until, 0);
}
#endif

static int set_enabled(const audio_codec_data_if_t *data, esp_codec_dev_type_t type, bool on)
{
    (void)data;
    bool speaker = type == ESP_CODEC_DEV_TYPE_OUT;
    bool *enabled = speaker ? &s_tx_on : &s_rx_on;
    i2s_chan_handle_t channel = speaker ? s_tx : s_rx;
    if (*enabled == on) return ESP_CODEC_DEV_OK;
#if CONFIG_MUSE_GOOUUU_CAMERA
    if (speaker && on && clear_stopped_speaker() != ESP_OK) return ESP_CODEC_DEV_DRV_ERR;
#endif
    esp_err_t err = on ? i2s_channel_enable(channel) : i2s_channel_disable(channel);
    if (err != ESP_OK) return ESP_CODEC_DEV_DRV_ERR;
    *enabled = on;
    if (speaker) s_resampler = (spotpear_resampler_t){0};
    else if (!on) s_dc_init = false;
    return ESP_CODEC_DEV_OK;
}

#if CONFIG_MUSE_GOOUUU_LOW_VOLUME_TEST
/* Use the existing resampled block for lookahead; no extra audio buffering. */
static void level_speech(int32_t *samples, int count)
{
    static int gain_q12 = 4096; /* 1.0x: peak-limit only, do not pump RMS into 3W 4-ohm speaker. */
    const int ceiling = 6553;   /* 20% hard peak ceiling for MAX98357A on shared USB 5V rail. */
    int peak = 0;
    for (int i = 0; i < count; ++i) {
        int pcm = samples[i] / 65536;
        int magnitude = pcm < 0 ? -pcm : pcm;
        if (magnitude > peak) peak = magnitude;
    }
    int target = 4096;
    if (peak && peak * target > ceiling * 4096) target = ceiling * 4096 / peak;
    if (target < gain_q12) gain_q12 = target;
    for (int i = 0; i < count; ++i) {
        if (gain_q12 < target) ++gain_q12;
        samples[i] = ((samples[i] / 65536) * gain_q12 / 4096) * 65536;
    }
}
#endif

static int write_speaker(const audio_codec_data_if_t *data, uint8_t *buffer, int bytes)
{
    (void)data;
    if (bytes < 0 || bytes % 4) return ESP_CODEC_DEV_WRITE_FAIL;
    const int16_t *stereo = (const int16_t *)buffer;
    int frames = bytes / 4;
    while (frames > 0) {
        const int count = frames < BLOCK_FRAMES ? frames : BLOCK_FRAMES;
        int32_t samples[BLOCK_FRAMES * 3 / 2];
        int produced = 0;
#if CONFIG_MUSE_GOOUUU_CAMERA
        /* Register before reading the gate so a racing capture sees each admitted write. */
        atomic_fetch_add(&s_speaker_writes, 1);
        bool quiet = atomic_load(&s_camera_quiet);
        if (quiet) atomic_fetch_sub(&s_speaker_writes, 1);
#endif
#if CONFIG_MUSE_GOOUUU_PAUSE_LCD_DURING_AUDIO
        bool audible = false;
#endif
        for (int i = 0; i < count; ++i) {
#if CONFIG_MUSE_GOOUUU_PAUSE_LCD_DURING_AUDIO
            audible |= stereo[2 * i] != 0;
#endif
            produced += spotpear_resample(&s_resampler, stereo[2 * i], &samples[produced]);
        }
        size_t wanted = (size_t)produced * sizeof(samples[0]), written = 0;
#if CONFIG_MUSE_GOOUUU_CAMERA
        if (quiet) {
            memset(samples, 0, wanted);
            s_resampler.previous = 0;  /* Never interpolate a discarded sample after unmute. */
#if CONFIG_MUSE_GOOUUU_PAUSE_LCD_DURING_AUDIO
            audible = false;
#endif
        }
#endif
#if CONFIG_MUSE_GOOUUU_PAUSE_LCD_DURING_AUDIO
        /* Calls write silence while listening. Keep the screen live in those gaps. */
        if (audible) note_playback();
#endif
#if CONFIG_MUSE_GOOUUU_MUTE_TEST
        memset(samples, 0, wanted);
#elif CONFIG_MUSE_GOOUUU_LOW_VOLUME_TEST
        level_speech(samples, produced);
#endif
        esp_err_t err = i2s_channel_write(s_tx, samples, wanted, &written, IO_TIMEOUT_MS);
#if CONFIG_MUSE_GOOUUU_CAMERA
        if (!quiet) atomic_fetch_sub(&s_speaker_writes, 1);
#endif
        if (err != ESP_OK || written != wanted) return ESP_CODEC_DEV_WRITE_FAIL;
#if CONFIG_MUSE_GOOUUU_STAGE_DIAGNOSTICS
        if (goouuu_diag_speaker_pending()) {
            for (int i = 0; i < produced; ++i) {
                if (samples[i]) {
                    goouuu_diag_note(GOO_SPEAKER_WRITTEN);
                    break;
                }
            }
        }
#endif
#if CONFIG_MUSE_GOOUUU_PAUSE_LCD_DURING_AUDIO
        if (audible) note_playback();  /* Account for a blocking I2S write. */
#endif
        stereo += 2 * count;
        frames -= count;
    }
    return ESP_CODEC_DEV_OK;
}

void goouuu_audio_set_mic_gain(esp_codec_dev_handle_t mic, int db)
{
    (void)mic;
    int bounded = db < 0 ? 0 : (db > 60 ? 60 : db);
    float relative = powf(10.0f, (bounded - MUSE_MIC_GAIN_TUNED) / 20.0f);
    atomic_store(&s_mic_gain_q16, (int)lroundf(relative * 65536.0f));
}

static int read_mic(const audio_codec_data_if_t *data, uint8_t *buffer, int bytes)
{
    (void)data;
    if (bytes < 0 || bytes % 4) return ESP_CODEC_DEV_READ_FAIL;
    int16_t *stereo = (int16_t *)buffer;
    int frames = bytes / 4;
    const int gain = atomic_load(&s_mic_gain_q16);
    while (frames > 0) {
        int count = frames < BLOCK_FRAMES ? frames : BLOCK_FRAMES;
        int32_t raw[BLOCK_FRAMES];
        size_t wanted = (size_t)count * sizeof(raw[0]), received = 0;
        if (i2s_channel_read(s_rx, raw, wanted, &received, IO_TIMEOUT_MS) != ESP_OK || received != wanted)
            return ESP_CODEC_DEV_READ_FAIL;
        for (int i = 0; i < count; ++i) {
            float x = (float)(raw[i] >> 12);
            if (!s_dc_init) {
                s_dc_prev_x = x;
                s_dc_prev_y = 0.0f;
                s_highpass_z1 = 0.0f;
                s_highpass_z2 = 0.0f;
                s_dc_init = true;
            }
            float y = x - s_dc_prev_x + 0.990f * s_dc_prev_y;
            s_dc_prev_x = x;
            s_dc_prev_y = y;
            float filtered = 0.96722728f * y + s_highpass_z1;
            s_highpass_z1 = -1.93445457f * y + 1.93338023f * filtered + s_highpass_z2;
            s_highpass_z2 = 0.96722728f * y - 0.9355289f * filtered;
            y = filtered;
            int64_t sample = (int64_t)lrintf(y) * gain / 65536;
            stereo[2 * i] = sample > INT16_MAX ? INT16_MAX :
                            sample < -INT16_MAX ? -INT16_MAX : (int16_t)sample;
            stereo[2 * i + 1] = 0;
        }
        stereo += 2 * count;
        frames -= count;
    }
    return ESP_CODEC_DEV_OK;
}

esp_err_t goouuu_audio_init(esp_codec_dev_handle_t *speaker, esp_codec_dev_handle_t *mic)
{
    if (!speaker || !mic) return ESP_ERR_INVALID_ARG;
    if (s_tx || s_rx) return ESP_ERR_INVALID_STATE;
    *speaker = NULL;
    *mic = NULL;

    i2s_chan_config_t tx = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    i2s_chan_config_t rx = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_1, I2S_ROLE_MASTER);
    tx.auto_clear_after_cb = true;
    tx.dma_desc_num = TX_DMA_BUFFERS;
    tx.dma_frame_num = TX_DMA_FRAMES;
    esp_err_t err = i2s_new_channel(&tx, &s_tx, NULL);
    if (err != ESP_OK) goto fail;
    err = i2s_new_channel(&rx, NULL, &s_rx);
    if (err != ESP_OK) goto fail;

    i2s_std_config_t cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(SPEAKER_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_MONO),
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED, .bclk = GPIO_NUM_40, .ws = GPIO_NUM_41,
            .dout = GPIO_NUM_39, .din = I2S_GPIO_UNUSED,
        },
    };
    cfg.slot_cfg.slot_mask = I2S_STD_SLOT_LEFT;
    err = i2s_channel_init_std_mode(s_tx, &cfg);
    if (err != ESP_OK) goto fail;
    cfg.clk_cfg.sample_rate_hz = MUSE_AUDIO_RATE;
    cfg.gpio_cfg.bclk = GPIO_NUM_2;
    cfg.gpio_cfg.ws = GPIO_NUM_1;
    cfg.gpio_cfg.din = GPIO_NUM_42;
    cfg.gpio_cfg.dout = I2S_GPIO_UNUSED;
    err = i2s_channel_init_std_mode(s_rx, &cfg);
    if (err != ESP_OK) goto fail;

    static const audio_codec_data_if_t out_if = { .enable = set_enabled, .write = write_speaker };
    static const audio_codec_data_if_t in_if = { .enable = set_enabled, .read = read_mic };
    esp_codec_dev_cfg_t out_cfg = { .dev_type = ESP_CODEC_DEV_TYPE_OUT, .data_if = &out_if };
    esp_codec_dev_cfg_t in_cfg = { .dev_type = ESP_CODEC_DEV_TYPE_IN, .data_if = &in_if };
    *speaker = esp_codec_dev_new(&out_cfg);
    *mic = esp_codec_dev_new(&in_cfg);
    if (*speaker && *mic) {
#if CONFIG_MUSE_GOOUUU_LOW_VOLUME_TEST
        static esp_codec_dev_vol_map_t vol_map[] = {
            { .vol = 0, .db_value = -50.0f },
            { .vol = 100, .db_value = -12.0f },
        };
        esp_codec_dev_vol_curve_t curve = {
            .vol_map = vol_map,
            .count = (int)(sizeof(vol_map) / sizeof(vol_map[0])),
        };
        esp_codec_dev_set_vol_curve(*speaker, &curve);
#endif
        return ESP_OK;
    }
    err = ESP_ERR_NO_MEM;
fail:
    if (*speaker) esp_codec_dev_delete(*speaker);
    if (*mic) esp_codec_dev_delete(*mic);
    *speaker = NULL;
    *mic = NULL;
    if (s_rx) i2s_del_channel(s_rx);
    if (s_tx) i2s_del_channel(s_tx);
    s_rx = NULL;
    s_tx = NULL;
    return err;
}

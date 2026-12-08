/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

#include <stdbool.h>
#include "esp_codec_dev.h"
#include "sdkconfig.h"
#include "esp_err.h"

#if CONFIG_MUSE_GOOUUU_PAUSE_LCD_DURING_AUDIO
bool goouuu_speaker_playback_active(void);
#endif

#if CONFIG_MUSE_GOOUUU_CAMERA
/* Task context. Acquire before powering the camera. On success, end exactly
 * once after camera shutdown. A failed acquisition needs no release. */
esp_err_t goouuu_speaker_quiet_begin(void);
void goouuu_speaker_quiet_end(void);
#endif

esp_err_t goouuu_audio_init(esp_codec_dev_handle_t *speaker, esp_codec_dev_handle_t *mic);
void goouuu_audio_set_mic_gain(esp_codec_dev_handle_t mic, int db);

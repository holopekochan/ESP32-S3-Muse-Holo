// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    GOO_WIFI_INIT, GOO_WIFI_READY, GOO_VOICE_START,
    GOO_MODEL_LOAD, GOO_MODEL_VERIFIED, GOO_MODEL_CREATE, GOO_MODEL_FAILED, GOO_MODEL_READY,
    GOO_BUTTON_CALL, GOO_WAKE_CALL, GOO_WAKE_PAUSED, GOO_CALL_READY,
    GOO_MIC_QUEUED, GOO_SPEAKER_WRITTEN, GOO_CALL_FAILED,
    GOO_WIFI_DRIVER_READY, GOO_WIFI_RADIO_START, GOO_WIFI_RADIO_READY, GOO_LINK_READY, GOO_UI_READY, GOO_STAGE_COUNT
} goouuu_stage_t;

void goouuu_diag_boot(void);
/* Snapshot of the preceding boot, before this boot records any checkpoints. */
bool goouuu_diag_previous_radio_interrupted(void);
void goouuu_diag_note(goouuu_stage_t stage);
bool goouuu_diag_speaker_pending(void);
void goouuu_diag_call_ended(bool normal);

#ifdef __cplusplus
}
#endif

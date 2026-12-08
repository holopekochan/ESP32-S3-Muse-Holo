// SPDX-License-Identifier: Apache-2.0
// GOOUUU diagnostic image only. Persist a bounded trace of numeric stages on
// one NVS key. NVS commits are atomic; no audio, names or identifiers are read.
#include "goouuu_diag.h"
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "muse_crashrec.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs.h"

_Static_assert(GOO_STAGE_COUNT < 32, "trace bitmask");
#define BIT_STAGE(s) (UINT32_C(1) << (s))
enum { TRACE_VERSION = 1, MAX_WRITES = 32 };
typedef struct {
    uint32_t version, stage, reached, internal_free, internal_largest, psram_free, psram_largest;
} trace_t;

static const char *const names[GOO_STAGE_COUNT] = {
    "wifi-init-enter", "wifi-init-return", "voice-start", "model-load-enter",
    "model-verified", "engine-create-enter", "model-failed", "model-ready",
    "button-call", "wake-call", "wake-paused", "call-ready", "mic-queued",
    "speaker-i2s-written", "call-failed", "wifi-driver-ready", "wifi-radio-start-enter",
    "wifi-radio-start-return", "link-initialized", "ui-built"
};
static const char *TAG = "goouuu_diag";
static nvs_handle_t handle;
static StaticSemaphore_t mutex_storage;
static SemaphoreHandle_t mutex;
static atomic_uint reached;
static atomic_bool previous_radio_interrupted;
static unsigned writes;
static bool record_present;

bool goouuu_diag_previous_radio_interrupted(void)
{
    return atomic_load(&previous_radio_interrupted);
}

// Called by the main task after NVS initialization, before Wi-Fi or the UI is released.
void goouuu_diag_boot(void)
{
    atomic_store(&previous_radio_interrupted, false);
    if (nvs_open("goo_diag", NVS_READWRITE, &handle) != ESP_OK) {
        ESP_LOGW(TAG, "diagnostic storage unavailable");
        return;
    }
    trace_t old = {0};
    size_t size = sizeof(old);
    esp_err_t err = nvs_get_blob(handle, "stage", &old, &size);
    if (err == ESP_OK && size == sizeof(old) && old.version == TRACE_VERSION &&
        old.stage < GOO_STAGE_COUNT && (old.reached & BIT_STAGE(old.stage))) {
        record_present = true;
        atomic_store(&previous_radio_interrupted, (old.reached & BIT_STAGE(GOO_WIFI_RADIO_START)) &&
                                                 !(old.reached & BIT_STAGE(GOO_WIFI_RADIO_READY)));
        ESP_LOGW(TAG, "previous last=%s mask=0x%08x internal=%u/%u psram=%u/%u (free/largest bytes)",
                 names[old.stage], (unsigned)old.reached, (unsigned)old.internal_free,
                 (unsigned)old.internal_largest, (unsigned)old.psram_free, (unsigned)old.psram_largest);
        for (unsigned i = 0; i < GOO_STAGE_COUNT; ++i)
            if (old.reached & BIT_STAGE(i)) ESP_LOGI(TAG, "previous reached %s", names[i]);
    } else if (err == ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGI(TAG, "no previous diagnostic record");
    } else {
        ESP_LOGW(TAG, "previous diagnostic record unavailable");
    }
    char crash[200], kept[260];
    const char *stage_name = record_present ? names[old.stage] : "unknown";
    bool crashed = muse_crashrec_this_boot(crash, sizeof(crash));
    if (!crashed && esp_reset_reason() == ESP_RST_BROWNOUT) {
        strlcpy(crash, "brownout", sizeof(crash));
        crashed = true;
    }
    if (crashed) {
        snprintf(kept, sizeof(kept), "%s; last stage %s", crash, stage_name);
        if (nvs_set_str(handle, "crash", kept) == ESP_OK) nvs_commit(handle);
    }
    size_t kept_len = sizeof(kept);
    if (nvs_get_str(handle, "crash", kept, &kept_len) == ESP_OK) ESP_LOGW(TAG, "kept crash: %s", kept);
    mutex = xSemaphoreCreateMutexStatic(&mutex_storage);
}

void goouuu_diag_note(goouuu_stage_t stage)
{
    if ((unsigned)stage >= GOO_STAGE_COUNT || !mutex) return;
    uint32_t bit = BIT_STAGE(stage);
    bool new_call = stage == GOO_BUTTON_CALL || stage == GOO_WAKE_CALL;
    if (!new_call && (atomic_load(&reached) & bit)) return; // high-rate audio fast path
    if (xSemaphoreTake(mutex, pdMS_TO_TICKS(25)) != pdTRUE) return;
    uint32_t seen = atomic_load(&reached);
    if (new_call) {
        // Retry after a failed call must show which stages belong to this attempt.
        seen &= ~(BIT_STAGE(GOO_BUTTON_CALL) | BIT_STAGE(GOO_WAKE_CALL) | BIT_STAGE(GOO_WAKE_PAUSED) |
                  BIT_STAGE(GOO_CALL_READY) | BIT_STAGE(GOO_MIC_QUEUED) | BIT_STAGE(GOO_SPEAKER_WRITTEN) |
                  BIT_STAGE(GOO_CALL_FAILED));
    }
    if (!(seen & bit)) {
        atomic_store(&reached, seen | bit);
        if (writes < MAX_WRITES - 1) { // reserve the final write to clear a completed call
            ++writes;
            const uint32_t internal = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
            trace_t rec = {TRACE_VERSION, (uint32_t)stage, seen | bit,
                           heap_caps_get_free_size(internal), heap_caps_get_largest_free_block(internal),
                           heap_caps_get_free_size(MALLOC_CAP_SPIRAM), heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM)};
            if (nvs_set_blob(handle, "stage", &rec, sizeof(rec)) == ESP_OK && nvs_commit(handle) == ESP_OK)
                record_present = true;
            else
                ESP_LOGW(TAG, "diagnostic stage write failed");
        }
    }
    xSemaphoreGive(mutex);
}

bool goouuu_diag_speaker_pending(void)
{
    unsigned seen = atomic_load(&reached);
    return (seen & BIT_STAGE(GOO_CALL_READY)) && !(seen & (BIT_STAGE(GOO_SPEAKER_WRITTEN) | BIT_STAGE(GOO_CALL_FAILED)));
}

void goouuu_diag_call_ended(bool normal)
{
    if (!normal || !(atomic_load(&reached) & BIT_STAGE(GOO_CALL_READY))) {
        goouuu_diag_note(GOO_CALL_FAILED);
        return;
    }
    if (!mutex || xSemaphoreTake(mutex, pdMS_TO_TICKS(25)) != pdTRUE) return;
    if (record_present && writes < MAX_WRITES) {
        ++writes;
        if (nvs_erase_key(handle, "stage") == ESP_OK && nvs_commit(handle) == ESP_OK) {
            record_present = false;
            atomic_store(&reached, 0);
        } else {
            ESP_LOGW(TAG, "diagnostic clear failed");
        }
    }
    xSemaphoreGive(mutex);
}

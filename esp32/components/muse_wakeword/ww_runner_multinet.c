// SPDX-License-Identifier: Apache-2.0
#include <math.h>
#include "ww_runner.h"
#include "esp_ns.h"
#include "muse_wakeword.h"
#include "ww_mn_archive.h"
#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif
#if CONFIG_MUSE_GOOUUU_STAGE_DIAGNOSTICS
#include "goouuu_diag.h"
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_mn_models.h"
#include "esp_mn_speech_commands.h"
#include "esp_timer.h"
#include "esp_partition.h"
#include "model_path.h"
#include "psa/crypto.h"

#if !CONFIG_SR_MN_EN_MULTINET5_SINGLE_RECOGNITION_QUANT8 || !CONFIG_MODEL_IN_FLASH
#error "Hey Holo requires the English MN5Q8 phoneme model and ESP-SR flash model reader"
#endif

static const char *TAG = "hey_holo";
static const char path[] = "/files/models/hey_holo_mn5.bin";
enum { MODEL_BYTES = WW_MN_ARCHIVE_BYTES };
static const uint8_t MODEL_SUBTYPE = 0x4e;
static const uint8_t model_sha256[32] = {
    0x73,0xa6,0x4a,0x34,0x75,0x39,0x84,0x67,0x04,0xf6,0xea,0xec,0xf5,0x6b,0x0a,0x90,
    0xd8,0x9b,0x77,0xf2,0x6a,0x92,0xbc,0xdb,0x59,0xc5,0x01,0xc1,0x5f,0xaf,0x8c,0xa0,
};
#define NS_FRAME_SAMPLES 160
#define TRAIN_SECONDS 12
#define DEFAULT_VARIANTS 0x3FFu

static const char *const PRONUNCIATIONS[] = {
    "hd hbLb", "hd hcLb", "hd hnLb", "hd heLb", "hf hbLb", "hd hbLc", "hd hoLo",
    "hd bLb", "d hbLb", "hdhbLb", "hd hwLb", "hf hnLb", "hd hbLe", "hi hbLb",
};
enum { PRONUNCIATION_COUNT = sizeof(PRONUNCIATIONS) / sizeof(PRONUNCIATIONS[0]) };

struct ww_runner {
    const void *supplied_pack;
    float threshold;
    bool file_backed;
    const char *previous_model_root;
    const void *mapped_pack;
    esp_partition_mmap_handle_t map_handle;
    srmodel_list_t *models;
    const esp_mn_iface_t *interface;
    model_iface_data_t *engine;
    bool listening, suppressed, heard_speech;
    size_t quiet_frames;
    float noise_rms;
    ns_handle_t ns;
    int16_t ns_in[NS_FRAME_SAMPLES];
    size_t ns_used;
    uint32_t variants;
    esp_mn_phrase_t phrases[PRONUNCIATION_COUNT];
    esp_mn_node_t nodes[PRONUNCIATION_COUNT + 1];
    int16_t *train_pcm;
    size_t train_len;
    volatile int train_state;
    volatile int train_matched;
    volatile bool train_requested;
    volatile bool train_abort;
    int16_t *chunk;
    size_t chunk_size, used;
    int64_t next_wake_us, retry_after_us;
    void (*score)(void *, float);
    void *score_ctx;
};

/* ESP-SR 2.5.2 exports the base-path setter beside get_model_base_path(),
 * but its public header declares only the getter. The pinned MN5 engine
 * uses this directory to open its coefficient files when no registry exists. */
extern void set_model_base_path(const char *base_path);

/* The app owns the files partition and coordinates mounts with owner-data
 * erasure. It never formats the partition to satisfy a wake-model request. */
extern bool muse_model_files_mount(void);
#ifdef ESP_PLATFORM
extern bool wifi_mgr_radio_ready(void);
#endif

static bool install_pronunciations(ww_runner_t *r, uint32_t mask)
{
    esp_mn_node_t *tail = &r->nodes[0];
    *tail = (esp_mn_node_t){0};
    for (int i = 0; i < PRONUNCIATION_COUNT; i++) {
        if (!(mask & (1u << i))) continue;
        r->phrases[i] = (esp_mn_phrase_t){.command_id = i + 1, .string = (char *)PRONUNCIATIONS[i],
                                          .phonemes = (char *)PRONUNCIATIONS[i]};
        r->nodes[i + 1] = (esp_mn_node_t){.phrase = &r->phrases[i]};
        tail->next = &r->nodes[i + 1];
        tail = tail->next;
    }
    esp_mn_error_t *errors = r->interface->set_speech_commands(r->engine, &r->nodes[0]);
    if (!errors || errors->num != 0) return false;
    r->interface->set_det_threshold(r->engine, r->threshold);
    r->interface->clean(r->engine);
    return true;
}

static void unload(ww_runner_t *r)
{
    /* MN5Q8 destroys its own command registry when it destroys the engine. */
    if (r->engine) r->interface->destroy(r->engine);
    if (r->models) esp_srmodel_deinit(r->models);
    /* The registry and the engine borrow pointers into the mapped archive. */
    if (r->mapped_pack) esp_partition_munmap(r->map_handle);
    r->mapped_pack = NULL;
    free(r->chunk);
    r->noise_rms = 0;
    free(r->train_pcm);
    r->train_pcm = NULL;
    if (r->train_state == WW_TRAIN_RECORDING || r->train_state == WW_TRAIN_TESTING) r->train_state = WW_TRAIN_IDLE;
    if (r->ns) ns_destroy(r->ns);
    r->ns = NULL;
    r->ns_used = 0;
    if (r->file_backed) {
        set_model_base_path(r->previous_model_root);
        ww_mn_archive_close();
        r->file_backed = false;
    }
    r->engine = NULL;
    r->models = NULL;
    r->chunk = NULL;
    r->used = 0;
    r->quiet_frames = 0;
    r->heard_speech = false;
}

void ww_runner_destroy(ww_runner_t *r)
{
    if (r) {
        unload(r);
        free(r);
    }
}

/* MN5Q8 uses unchecked small allocations in its model registry. Measured
 * with the S3 build's allocator: 2,372,568 bytes beyond the weight file
 * at peak, largest engine request 160,020; internal peak 24,508 bytes.
 * Leave headroom for concurrent UI/network activity and allocator metadata. */
static bool memory_available(void)
{
    const size_t engine_min = 2496 * 1024;
    size_t external = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    size_t external_block = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM);
    size_t internal = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    size_t internal_block = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (external >= engine_min &&
        external_block >= 164 * 1024 &&
        internal >= 30 * 1024 && internal_block >= 8 * 1024) return true;
    ESP_LOGW(TAG, "deferring recognizer: PSRAM free/largest %u/%u, internal free/largest %u/%u",
             (unsigned)external, (unsigned)external_block, (unsigned)internal, (unsigned)internal_block);
    return false;
}

static bool load(ww_runner_t *r)
{
#if CONFIG_MUSE_GOOUUU_STAGE_DIAGNOSTICS
    goouuu_diag_note(GOO_MODEL_LOAD);
#endif
    /* The upstream registry and command list are singletons. */
    if (get_static_srmodels() != NULL) {
        ESP_LOGW(TAG, "ESP-SR model registry is already in use");
#if CONFIG_MUSE_GOOUUU_STAGE_DIAGNOSTICS
        goouuu_diag_note(GOO_MODEL_FAILED);
#endif
        return false;
    }
    const esp_partition_t *partition = r->supplied_pack ? NULL :
        esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, "holo_model");
    if (!memory_available()) {
#if CONFIG_MUSE_GOOUUU_STAGE_DIAGNOSTICS
        goouuu_diag_note(GOO_MODEL_FAILED);
#endif
        return false;
    }
    size_t external_before = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    size_t internal_before = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    const void *pack = r->supplied_pack;
    if (partition) {
        if (partition->subtype != MODEL_SUBTYPE || !partition->readonly || partition->size < MODEL_BYTES) {
            ESP_LOGE(TAG, "invalid holo_model partition type, access flags or length");
            goto fail;
        }
        if (esp_partition_mmap(partition, 0, MODEL_BYTES, ESP_PARTITION_MMAP_DATA,
                               &r->mapped_pack, &r->map_handle) != ESP_OK) {
            ESP_LOGE(TAG, "cannot map holo_model flash partition");
            goto fail;
        }
        pack = r->mapped_pack;
        ESP_LOGI(TAG, "using flash-mapped holo_model weights");
    } else if (!pack) {
        if (!muse_model_files_mount() || !ww_mn_archive_open(path, model_sha256)) {
            ESP_LOGE(TAG, "cannot open and verify the LittleFS MN5Q8 archive");
            goto fail;
        }
        r->file_backed = true;
        r->previous_model_root = get_model_base_path();
        set_model_base_path(WW_MN_VFS_ROOT);
        ESP_LOGI(TAG, "using verified LittleFS model through the file loader");
    }
    if (pack) {
        uint8_t digest[32];
        size_t n = 0;
        if (psa_crypto_init() != PSA_SUCCESS ||
            psa_hash_compute(PSA_ALG_SHA_256, pack, MODEL_BYTES, digest, sizeof(digest), &n) != PSA_SUCCESS ||
            n != sizeof(digest) || memcmp(digest, model_sha256, n)) {
            ESP_LOGE(TAG, "incorrect MN5Q8 model digest");
            goto fail;
        }
    }
#if CONFIG_MUSE_GOOUUU_STAGE_DIAGNOSTICS
    goouuu_diag_note(GOO_MODEL_VERIFIED);
#endif
    /* Loading and hashing LittleFS can overlap changes in the UI/network heaps. */
    if (!memory_available()) goto fail;
    static char file_model_name[] = "mn5q8_en";
    char *name = file_model_name;
    if (pack) {
        r->models = srmodel_load(pack);
        name = r->models ? esp_srmodel_filter(r->models, ESP_MN_PREFIX, ESP_MN_ENGLISH) : NULL;
    }
    if (!name || !(r->interface = esp_mn_handle_from_name(name))) {
        ESP_LOGE(TAG, "English MN5Q8 model unavailable in ESP-SR");
        goto fail;
    }
#if CONFIG_MUSE_GOOUUU_STAGE_DIAGNOSTICS
    goouuu_diag_note(GOO_MODEL_CREATE);
#endif
    if (!(r->engine = r->interface->create(name, 6000))) {
        ESP_LOGE(TAG, "cannot create recognizer; internal free %u, PSRAM free %u",
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
        goto fail;
    }
    int frame = r->interface->get_samp_chunksize(r->engine);
    if (frame <= 0 || frame > 16000 || r->interface->get_samp_rate(r->engine) != 16000) goto fail;
    r->chunk_size = (size_t)frame;
    r->chunk = heap_caps_aligned_alloc(16, r->chunk_size * sizeof(*r->chunk), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    r->ns = ns_pro_create(NS_FRAME_LENGTH_MS, 1, 16000);
    if (!r->chunk || !r->ns || esp_mn_commands_alloc(r->interface, r->engine) != ESP_OK) goto fail;
    if (!install_pronunciations(r, r->variants)) goto fail;
    size_t external_after = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    size_t internal_after = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
#if CONFIG_MUSE_GOOUUU_STAGE_DIAGNOSTICS
    goouuu_diag_note(GOO_MODEL_READY);
#endif
    ESP_LOGI(TAG, "Hey Holo ready: %u samples, threshold %.2f; external heap %u -> %u, internal heap %u -> %u",
             (unsigned)frame, (double)r->threshold, (unsigned)external_before, (unsigned)external_after,
             (unsigned)internal_before, (unsigned)internal_after);
    return true;
fail:
#if CONFIG_MUSE_GOOUUU_STAGE_DIAGNOSTICS
    goouuu_diag_note(GOO_MODEL_FAILED);
#endif
    ESP_LOGE(TAG, "Hey Holo initialization failed");
    unload(r);
    return false;
}

ww_runner_t *ww_runner_create(const ww_config_t *cfg)
{
    if (cfg && ((cfg->sample_rate_hz && cfg->sample_rate_hz != 16000) ||
                (cfg->model && cfg->model_len != MODEL_BYTES) || cfg->vad != WW_VAD_ENERGY)) return NULL;
    ww_runner_t *r = calloc(1, sizeof(*r));
    if (!r) return NULL;
    r->supplied_pack = cfg ? cfg->model : NULL;
    r->threshold = cfg && cfg->sensitivity == WW_SENSITIVITY_LOW ? 0.94f :
                   cfg && cfg->sensitivity == WW_SENSITIVITY_HIGH ? 0.85f : 0.90f;
    r->listening = !cfg || !cfg->start_paused;
    r->variants = DEFAULT_VARIANTS;
    /* A cold boot can transiently lack RAM while other services initialize.
     * Keep the control handle so the wake task and on/off control can recover. */
    ww_runner_retry_if_due(r);
    return r;
}

void ww_runner_retry_if_due(ww_runner_t *r)
{
    if (!r || r->engine || !r->listening || r->suppressed) return;
    int64_t now = esp_timer_get_time();
#ifdef ESP_PLATFORM
    /* Never load MultiNet (2.17 MB flash read + SHA-256 + 2.4 MB PSRAM)
     * until Wi-Fi radio startup has finished, plus 2 s for association. */
    if (!wifi_mgr_radio_ready()) {
        r->retry_after_us = now + 2000000;
        return;
    }
#endif
    if (now < r->retry_after_us) return;
    if (!load(r)) r->retry_after_us = now + 5000000;
}

void ww_runner_reset(ww_runner_t *r)
{
    if (!r) return;
    r->used = 0;
    r->quiet_frames = 0;
    r->heard_speech = false;
    if (r->engine) r->interface->clean(r->engine);
    else ww_runner_retry_if_due(r);
}

static void update_resources(ww_runner_t *r)
{
    if (r->listening && !r->suppressed) {
        r->retry_after_us = esp_timer_get_time() + 500000;
        ww_runner_retry_if_due(r);
    } else if (r->engine) {
        unload(r);
        ESP_LOGI(TAG, "recognizer suspended, engine and model pack released");
    }
}

void ww_runner_set_listening(ww_runner_t *r, bool on)
{
    if (r && r->listening != on) {
        r->listening = on;
        update_resources(r);
    }
}

void ww_runner_set_suppressed(ww_runner_t *r, bool on)
{
    if (r && r->suppressed != on) {
        r->suppressed = on;
        update_resources(r);
    }
}

bool ww_runner_ok(ww_runner_t *r) { return r && (r->engine || !r->listening || r->suppressed); }

void ww_runner_set_score_hook(ww_runner_t *r, void (*fn)(void *, float), void *ctx)
{
    if (r) { r->score = fn; r->score_ctx = ctx; }
}

/* MultiNet can keep a nonmatching utterance in its decoding history until
 * the six-second command timeout. Start a fresh search once after one full
 * second below the existing speech-energy threshold. All PCM still reaches
 * the detector, including quiet speech and the pause. */
static void clear_after_pause(ww_runner_t *r)
{
    int64_t sum_sq = 0;
    for (size_t i = 0; i < r->chunk_size; i++) sum_sq += (int64_t)r->chunk[i] * r->chunk[i];
    int32_t rms = (int32_t)sqrtf((float)(sum_sq / (int64_t)r->chunk_size));
    if (!r->noise_rms || rms < r->noise_rms) r->noise_rms = rms;
    else r->noise_rms += (rms - r->noise_rms) / 64.0f;
    int32_t gate = 2.0f * r->noise_rms > MUSE_WAKEWORD_ENERGY_RMS_DEFAULT ? (int32_t)(2.0f * r->noise_rms) : MUSE_WAKEWORD_ENERGY_RMS_DEFAULT;
    if (rms >= gate) {
        r->heard_speech = true;
        r->quiet_frames = 0;
    } else if (r->heard_speech) {
        r->quiet_frames += r->chunk_size;
        if (r->quiet_frames >= 16000) {
            r->interface->clean(r->engine);
            r->heard_speech = false;
            r->quiet_frames = 0;
        }
    }
}

static ww_event_t feed_chunks(ww_runner_t *r, const int16_t *pcm, size_t frames)
{
    ww_event_t event = WW_EVENT_NONE;
    while (frames) {
        size_t count = r->chunk_size - r->used;
        if (count > frames) count = frames;
        memcpy(r->chunk + r->used, pcm, count * sizeof(*pcm));
        pcm += count;
        frames -= count;
        r->used += count;
        if (r->used < r->chunk_size) continue;
        r->used = 0;
        clear_after_pause(r);
        esp_mn_state_t state = r->interface->detect(r->engine, r->chunk);
        if (state == ESP_MN_STATE_DETECTING) continue;
        if (state == ESP_MN_STATE_DETECTED) {
            esp_mn_results_t *result = r->interface->get_results(r->engine);
            if (result && result->num && result->command_id[0] >= 1) {
                if (r->score) r->score(r->score_ctx, result->prob[0]);
                int64_t now = esp_timer_get_time();
                if (now >= r->next_wake_us) {
                    event = WW_EVENT_WAKE;
                    r->next_wake_us = now + 2000000;
                }
            }
        }
        r->interface->clean(r->engine);
    }
    return event;
}

static void train_pronunciations(ww_runner_t *r)
{
    r->train_state = WW_TRAIN_TESTING;
    uint32_t heard = 0;
    int matched = 0;
    r->train_abort = false;
    ns_handle_t fresh_ns = ns_pro_create(NS_FRAME_LENGTH_MS, 1, 16000);
    if (fresh_ns && install_pronunciations(r, (1u << PRONUNCIATION_COUNT) - 1)) {
        ns_destroy(r->ns);
        r->ns = fresh_ns;
        fresh_ns = NULL;
        r->used = 0;
        int16_t cleaned[NS_FRAME_SAMPLES];
        for (size_t pos = 0; !r->train_abort && pos + NS_FRAME_SAMPLES <= r->train_len; pos += NS_FRAME_SAMPLES) {
            ns_process(r->ns, r->train_pcm + pos, cleaned);
            for (size_t i = 0; i < NS_FRAME_SAMPLES; i++) {
                r->chunk[r->used++] = cleaned[i];
                if (r->used < r->chunk_size) continue;
                r->used = 0;
                esp_mn_state_t state = r->interface->detect(r->engine, r->chunk);
                if (state == ESP_MN_STATE_DETECTING) continue;
                if (state == ESP_MN_STATE_DETECTED) {
                    esp_mn_results_t *result = r->interface->get_results(r->engine);
                    if (result && result->num && result->command_id[0] >= 1) {
                        heard |= 1u << (result->command_id[0] - 1);
                        matched++;
                    }
                }
                r->interface->clean(r->engine);
            }
            if ((pos / NS_FRAME_SAMPLES) % 8 == 7) vTaskDelay(1);
        }
    }
    if (fresh_ns) ns_destroy(fresh_ns);
    if (r->train_abort) matched = 0;
    if (matched) r->variants = heard | 1u;
    bool installed = install_pronunciations(r, r->variants);
    r->used = 0;
    r->ns_used = 0;
    free(r->train_pcm);
    r->train_pcm = NULL;
    r->train_matched = matched;
    r->train_state = matched && installed ? WW_TRAIN_DONE : WW_TRAIN_FAILED;
}

bool ww_runner_train_start(ww_runner_t *r)
{
    if (!r || r->train_requested || r->train_state == WW_TRAIN_RECORDING || r->train_state == WW_TRAIN_TESTING) return false;
    r->train_requested = true;
    return true;
}

ww_train_state_t ww_runner_train_state(ww_runner_t *r, int *seconds_left, int *matched)
{
    if (!r) return WW_TRAIN_IDLE;
    if (seconds_left) *seconds_left = TRAIN_SECONDS - (int)(r->train_len / 16000);
    if (matched) *matched = r->train_matched;
    return (ww_train_state_t)r->train_state;
}

void ww_runner_abort_training(ww_runner_t *r)
{
    if (r) r->train_abort = true;
}

void ww_runner_set_variants(ww_runner_t *r, uint32_t mask)
{
    mask &= (1u << PRONUNCIATION_COUNT) - 1;
    if (r && mask) r->variants = mask;
}

uint32_t ww_runner_variants(ww_runner_t *r) { return r ? r->variants : 0; }

ww_event_t ww_runner_feed(ww_runner_t *r, const int16_t *pcm, size_t frames)
{
    if (!r || !r->engine || !pcm || !r->listening || r->suppressed) return WW_EVENT_NONE;
    if (r->train_requested) {
        r->train_requested = false;
        free(r->train_pcm);
        r->train_pcm = heap_caps_malloc(TRAIN_SECONDS * 16000 * sizeof(int16_t), MALLOC_CAP_SPIRAM);
        r->train_len = 0;
        r->train_matched = 0;
        r->train_state = r->train_pcm ? WW_TRAIN_RECORDING : WW_TRAIN_FAILED;
    }
    if (r->train_state == WW_TRAIN_RECORDING && r->train_pcm) {
        size_t room = TRAIN_SECONDS * 16000 - r->train_len, take = frames < room ? frames : room;
        memcpy(r->train_pcm + r->train_len, pcm, take * sizeof(*pcm));
        r->train_len += take;
        if (r->train_len >= TRAIN_SECONDS * 16000) train_pronunciations(r);
        return WW_EVENT_NONE;
    }
    ww_event_t event = WW_EVENT_NONE;
    while (frames) {
        size_t count = NS_FRAME_SAMPLES - r->ns_used;
        if (count > frames) count = frames;
        memcpy(r->ns_in + r->ns_used, pcm, count * sizeof(*pcm));
        pcm += count;
        frames -= count;
        r->ns_used += count;
        if (r->ns_used < NS_FRAME_SAMPLES) continue;
        r->ns_used = 0;
        int16_t cleaned[NS_FRAME_SAMPLES];
        ns_process(r->ns, r->ns_in, cleaned);
        if (feed_chunks(r, cleaned, NS_FRAME_SAMPLES) == WW_EVENT_WAKE) event = WW_EVENT_WAKE;
    }
    return event;
}

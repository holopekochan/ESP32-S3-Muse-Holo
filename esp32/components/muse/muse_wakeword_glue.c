/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

/* Built only with CONFIG_MUSE_WAKEWORD_ENABLE (components/muse/CMakeLists.txt);
 * the header has the no-op stubs for builds without it. */
#include "muse_wakeword_glue.h"

#include "sdkconfig.h"

#if CONFIG_MUSE_WAKEWORD_ENABLE

#include <inttypes.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/idf_additions.h"
#include "freertos/stream_buffer.h"
#include "freertos/task.h"

#include "muse_audio.h"
#include "muse_input.h"
#include "muse_mem.h"
#include "muse_settings.h"
#include "muse_state.h"
#include "muse_voice.h"
#include "muse_wakeword.h"
#include "ww_runner.h"

static const char *TAG = "muse_wake";

#define HOLO_CALL_TAP (CONFIG_MUSE_BOARD_GOOUUU_S3_CAM_V15 && CONFIG_MUSE_WAKEWORD_HOLO_MULTINET && CONFIG_MUSE_REALTIME_VOICE)
#define TAP_CHUNKS 25                                  /* 500 ms of scheduling slack */
#define ITEM_BYTES (sizeof(muse_ww_chunk_t))           /* a numbered chunk */
_Static_assert(MUSE_AUDIO_CHUNK == MUSE_WW_CHUNK_FRAMES, "the tap carries whole muse_audio chunks");
_Static_assert(MUSE_WAKEWORD_BACKLOG_CHUNKS >= TAP_CHUNKS + 2,
               "the recorder's backlog must cover a full tap plus the chunks read before it starts");
_Static_assert((MUSE_WAKEWORD_BACKLOG_CHUNKS & (MUSE_WAKEWORD_BACKLOG_CHUNKS - 1)) == 0,
               "a power of two keeps the history's slots continuous across the number wrap");
#define PRE_FRAMES (MUSE_AUDIO_RATE)                   /* 1 s of upload pre-roll */
#define WAKE_TASK_STACK 8192
#define WAKE_TASK_PRIO 5                               /* below muse_voice (6) */

static QueueHandle_t s_queue;
static ww_runner_t *s_runner;
#if CONFIG_MUSE_WAKEWORD_HOLO_MULTINET
static volatile bool s_train_saved = true;
#endif
static muse_wakeword_core_t s_core;
/* voice_task -> wake task, in whole chunks. */
#if HOLO_CALL_TAP
/* The model reloads after each call. Keep the newest two seconds while the
 * worker is reading it, so an utterance near the end of reload can survive. */
enum { CALL_TAP_CHUNKS = 100, CALL_TAP_MAX_US = 2000000, PCM_FRESH_US = 300000 };
typedef struct {
    muse_ww_chunk_t chunk;
    int64_t captured_us;
    unsigned generation;
} call_tap_item_t;
static QueueHandle_t s_tap;
static atomic_uint s_feed_generation = 1;
static portMUX_TYPE s_pcm_lock = portMUX_INITIALIZER_UNLOCKED;
static unsigned s_pcm_generation;
static int64_t s_last_pcm_us;
#else
static StreamBufferHandle_t s_tap;
#endif
static volatile uint32_t s_tap_drops;   /* frames; voice_task only writes */
/* voice_task only: its numbered copy of the last 32 chunks it tapped,
 * for the recorder's backlog (muse_wakeword_take_backlog). */
static muse_ww_history_t s_hist;
static muse_ww_chunk_t *s_hist_slots;
/* Set by the wake task before it posts a hands-free press: the number of
 * the first chunk after the seed, which the recorder appends from. */
static atomic_uint s_seed_end;
static atomic_bool s_backlog_owed;
static uint32_t s_last_seq;    /* wake task only: the chunk being ticked */
static bool s_have_seq;        /* wake task only: s_last_seq is set */
static muse_ww_ring_t s_pre;    /* wake task only: upload pre-roll */
static int16_t *s_snap;         /* PRE_FRAMES, for muse_voice_seed_preroll */
static atomic_bool s_started;
/* Cross-task control surface: other tasks only publish the desired
 * flags below (and the PTT edge flags). The wake task is the single
 * reader of the tap and the single writer of the pre-roll ring, the
 * session core, and the runner, applying flag transitions at its loop
 * boundary in apply_requests(). That keeps the runner single-threaded
 * (see ww_runner.h). Writers: s_enabled and s_disables any task;
 * s_playback, s_ptt_turn and s_pending_* muse_voice; s_applied_* and the
 * rest the wake task. */
static atomic_bool s_enabled;      /* desired listening opt-in */
/* Disable generation: bumped by every disable. A press carries the value
 * from when its wake was heard, and muse_voice drops the turn once it
 * moves (muse_wakeword_turn_wanted): audio already streamed has left, but
 * nothing more leaves once listening is off, and the note isn't committed
 * or kept. */
static atomic_uint s_disables;
static uint32_t s_arm_gen;           /* wake task only: s_disables when the wake was heard */
static atomic_bool s_playback;     /* desired: own-voice playback active */
static atomic_bool s_ptt_turn;     /* desired: physical PTT turn recording */
#if CONFIG_MUSE_WAKEWORD_HOLO_MULTINET
/* The voice task issues one request per call. Only the runner owner acknowledges. */
static atomic_uint s_call_pause_request, s_call_pause_ack;
#endif
static atomic_bool s_pending_down, s_pending_up;   /* physical, from muse_voice */
static atomic_bool s_applied_enabled;   /* wake task applies; taps/status read */
static atomic_bool s_applied_playback;           /* wake task only */
static atomic_bool s_applied_ptt_turn;           /* wake task only */
static muse_wakeword_stats_t s_stats_snap;   /* wake task writes, status reads */
static int s_state_snap;
static atomic_bool s_runner_ok = true;   /* wake task writes: the runner can detect */
static uint32_t s_capture_chunks;                    /* wake task only, for the log */
static size_t s_seeded_frames;
static bool s_up_owed;   /* wake task only: a synthetic release the full queue refused */
static int64_t s_armed_us;   /* wake task only: when the waiting wake was heard */
static volatile bool s_turn_end_req;   /* muse_voice ended the hands-free turn itself */

const char *muse_wakeword_runner_kind(void)
{
#if CONFIG_MUSE_WAKEWORD_HOLO_MULTINET
    return "multinet5q8-en";
#else
    return "executorch";
#endif
}

bool muse_wakeword_enabled(void)
{
    return s_started && s_enabled;
}

bool muse_wakeword_turn_wanted(uint32_t disables)
{
    return s_started && atomic_load(&s_disables) == disables;
}

#if HOLO_CALL_TAP
static bool fresh_detector_audio(void)
{
    portENTER_CRITICAL(&s_pcm_lock);
    unsigned generation = s_pcm_generation;
    int64_t captured = s_last_pcm_us;
    portEXIT_CRITICAL(&s_pcm_lock);
    return generation == atomic_load(&s_feed_generation) && esp_timer_get_time() - captured <= PCM_FRESH_US;
}

static void publish_detector_audio(const call_tap_item_t *item)
{
    portENTER_CRITICAL(&s_pcm_lock);
    s_last_pcm_us = item->captured_us;
    s_pcm_generation = item->generation;
    portEXIT_CRITICAL(&s_pcm_lock);
}
#endif

bool muse_wakeword_listening(void)
{
#if HOLO_CALL_TAP
    if (s_playback || !fresh_detector_audio()) return false;
#endif
    /* A runner whose model failed to load or run hears nothing:
     * not listening until a reset reloads it. */
    /* Off as soon as a disable is requested (s_enabled), not only once the
     * wake task applies it: the wake task applies it before the next chunk,
     * so nothing more is heard, and wakeword.disable's reply and the
     * indicator must not say listening. On only once applied. */
    return s_started && s_enabled && s_applied_enabled && s_runner_ok && !s_applied_playback &&
           !s_ptt_turn && !s_applied_ptt_turn && !muse_voice_resting();
}

#if CONFIG_MUSE_WAKEWORD_HOLO_MULTINET
bool muse_wakeword_train_start(void)
{
    if (!muse_wakeword_listening()) return false;
    s_train_saved = false;
    return ww_runner_train_start(s_runner);
}

void muse_wakeword_train_text(char *buf, size_t n)
{
    int seconds_left = 0, matched = 0;
    switch (ww_runner_train_state(s_runner, &seconds_left, &matched)) {
    case WW_TRAIN_RECORDING:
        snprintf(buf, n, "Say it 5x %ds", seconds_left);
        break;
    case WW_TRAIN_TESTING:
        strlcpy(buf, "Testing", n);
        break;
    case WW_TRAIN_DONE:
        snprintf(buf, n, "Matched %d", matched);
        break;
    case WW_TRAIN_FAILED:
        strlcpy(buf, "No match", n);
        break;
    default:
        strlcpy(buf, muse_wakeword_listening() ? "Start" : "Wake off", n);
        break;
    }
}
#endif

const char *muse_wakeword_wait_reason(void)
{
    if (!s_started) return "Wait:init";
    if (!s_enabled || !s_applied_enabled) return "Wait:en";
    if (!s_runner_ok) return "Wait:run";
    if (s_ptt_turn || s_applied_ptt_turn) return "Wait:ptt";
    if (s_playback || s_applied_playback) return "Wait:pb";
    if (muse_voice_resting()) return "Wait:rest";
#if HOLO_CALL_TAP
    if (!fresh_detector_audio()) return "Wait:pcm";
#endif
    return "Waiting";
}

void muse_wakeword_set_ptt_turn(bool active)
{
#if !CONFIG_MUSE_WAKEWORD_HOLO_MULTINET
    if (!s_started) return;
#endif
    /* A button can start a call before the MultiNet task has even started. */
#if HOLO_CALL_TAP
    if (atomic_exchange(&s_ptt_turn, active) != active) atomic_fetch_add(&s_feed_generation, 1);
#else
    s_ptt_turn = active;   /* applied by the wake task */
#endif
}

#if CONFIG_MUSE_WAKEWORD_HOLO_MULTINET
bool muse_wakeword_pause_for_call(void)
{
    muse_wakeword_set_ptt_turn(true);
    ww_runner_abort_training(s_runner);
    unsigned request = atomic_fetch_add(&s_call_pause_request, 1) + 1;
    if (!s_started) return true;  /* Worker publishes started before its first load. */
    int64_t deadline = esp_timer_get_time() + 3000000;
    while (atomic_load(&s_call_pause_ack) != request) {
        if (esp_timer_get_time() >= deadline) {
            muse_wakeword_set_ptt_turn(false);
            ESP_LOGW(TAG, "timed out waiting for wake recognizer to release call memory");
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(10) + 1);
    }
    return true;
}
#endif

void muse_wakeword_on_audio(const int16_t *pcm, size_t frames)
{
#if HOLO_CALL_TAP
    unsigned generation = atomic_load(&s_feed_generation);
    if (!s_started || !s_enabled || s_ptt_turn || s_playback) return;
#else
    if (!s_started || !s_applied_enabled) return;
#endif
    if (frames != MUSE_AUDIO_CHUNK) {
        s_tap_drops += frames;   /* the voice loops only ever pass whole chunks */
        return;
    }
    /* Numbered and kept for the recorder first, so a chunk the full tap
     * drops still reaches a hands-free note. */
    const muse_ww_chunk_t *item = muse_ww_history_push(&s_hist, pcm);
#if HOLO_CALL_TAP
    /* The voice task is the sole writer. The queue also protects a racing
     * reader when replacing the oldest chunk under sustained overload. */
    static call_tap_item_t outgoing;
    if (!uxQueueSpacesAvailable(s_tap) && xQueueReceive(s_tap, &outgoing, 0) == pdTRUE) {
        s_tap_drops += frames;
    }
    outgoing.chunk = *item;
    outgoing.generation = generation;
    outgoing.captured_us = esp_timer_get_time();
    if (xQueueSend(s_tap, &outgoing, 0) != pdTRUE) s_tap_drops += frames;
#else
    /* Whole items or nothing: a send into too little space would be
     * partial, so check first. Space only grows between the check and the
     * send (this is the only writer). On overload the newest chunk drops. */
    if (xStreamBufferSpacesAvailable(s_tap) >= ITEM_BYTES) {
        xStreamBufferSend(s_tap, item, ITEM_BYTES, 0);
    } else {
        s_tap_drops += frames;
    }
#endif
}

void muse_wakeword_note_ptt(bool down)
{
    if (down) {
        atomic_store(&s_pending_down, true);
    } else {
        atomic_store(&s_pending_up, true);
    }
}

bool muse_wakeword_take_backlog(const int16_t *chunks[], size_t max, size_t *count)
{
    *count = 0;
    if (!s_started || !atomic_exchange(&s_backlog_owed, false)) {
        return true;   /* nothing owed: the seed stands alone */
    }
    bool complete;
    *count = muse_ww_history_since(&s_hist, atomic_load(&s_seed_end), chunks, max, &complete);
    if (!complete) {
        ESP_LOGW(TAG, "hands-free note dropped: audio after its seed was lost to overload");
    }
    return complete;
}

void muse_wakeword_turn_ended(void)
{
    if (!s_started) {
        return;
    }
    s_turn_end_req = true;   /* applied by the wake task */
}

void muse_wakeword_set_playback(bool on)
{
    if (!s_started) {
        return;
    }
#if HOLO_CALL_TAP
    if (atomic_exchange(&s_playback, on) != on) atomic_fetch_add(&s_feed_generation, 1);
#else
    s_playback = on;   /* applied by the wake task */
#endif
}

void muse_wakeword_set_enabled(bool on)
{
    if (!s_started) {
        /* Init failed, so nothing listens. Saving "on" would start
         * listening at a later boot nobody asked for; "off" still saves. */
        if (!on) {
            muse_settings_set_wakeword_on(false);
        }
        return;
    }
    muse_settings_set_wakeword_on(on);
    /* Publish only. The wake task applies the transition, so a
     * redundant enable cannot reset a live session out from under
     * muse_voice (which would orphan the synthetic hold). */
#if HOLO_CALL_TAP
    if (atomic_exchange(&s_enabled, on) != on) atomic_fetch_add(&s_feed_generation, 1);
#else
    s_enabled = on;
#endif
    if (!on) {
        atomic_fetch_add(&s_disables, 1);
    }
    /* A voice task resting asleep on battery re-checks now rather than at
     * its 60 s backstop: listening keeps the codecs on. */
    muse_state_nudge();
}

static bool post_ptt(muse_ptt_t type)
{
    /* The current input epoch, like a real edge: muse_voice cancels a press
     * whose epoch is stale, so a zero here would end every hands-free turn
     * once any real edge had been dropped. */
    muse_input_event_t ev = { .type = type, .synthetic = true, .epoch = muse_input_call_epoch(),
                              .at_us = esp_timer_get_time(), .disables = s_arm_gen };
    if (xQueueSend(s_queue, &ev, 0) != pdTRUE) {
        ESP_LOGW(TAG, "input queue full, synthetic %s %s", type == MUSE_PTT_DOWN ? "down" : "up",
                 type == MUSE_PTT_DOWN ? "dropped" : "retried next chunk");
        return false;
    }
    return true;
}

/* One core tick and everything its actions mean for the device. */
static void tick(const muse_wakeword_input_t *in)
{
    /* A release the full queue refused goes first: without it the turn
     * it ends would record to its 15 s cap. */
    if (s_up_owed && post_ptt(MUSE_PTT_UP)) {
        s_up_owed = false;
    }
    muse_ww_state_t before = muse_wakeword_core_state(&s_core);
    uint32_t act = muse_wakeword_core_tick(&s_core, in);
    muse_ww_state_t now = muse_wakeword_core_state(&s_core);
    if (now == MUSE_WW_CAPTURING || now == MUSE_WW_CAPTURING_PTT) {
        s_capture_chunks++;
    }
    if (before == MUSE_WW_IDLE && now == MUSE_WW_ARMED) {
        ESP_LOGI(TAG, "wake heard (runner=%s), listening for speech", muse_wakeword_runner_kind());
        s_armed_us = esp_timer_get_time();
        s_arm_gen = atomic_load(&s_disables);
        muse_state_set_asleep(false);   /* like a talk press: the prompt must be seen */
#if CONFIG_MUSE_BOARD_GOOUUU_S3_CAM_V15 && CONFIG_MUSE_REALTIME_VOICE
        /* Wake opens a new conversation. Never seed it with idle-room audio. */
        muse_wakeword_core_abort(&s_core);
        muse_ww_ring_clear(&s_pre);
        muse_input_event_t start = { .type = MUSE_WAKE_START_CALL, .synthetic = true,
            .epoch = muse_input_call_epoch(), .disables = s_arm_gen, .at_us = esp_timer_get_time() };
        if (xQueueSend(s_queue, &start, 0) != pdTRUE) ESP_LOGW(TAG, "wake call request dropped");
        return;
#else
        muse_state_set_caption("HEY MUSE HEARD - SPEAK NOW");
#endif
    }
    if (act & MUSE_WW_ACTION_POST_PTT_DOWN) {
        /* The seed is the pre-roll through this chunk (at most 1 s). The
         * voice task may already have tapped later chunks that this task
         * hasn't reached (up to TAP_CHUNKS under load): the recorder takes
         * those from its own numbered copy, from s_seed_end on, so the note
         * runs on without a gap or a repeat. Endpointing still trails live
         * audio by that backlog. */
        s_seeded_frames = muse_ww_ring_snapshot(&s_pre, s_snap, PRE_FRAMES);
        muse_voice_seed_preroll(s_snap, s_seeded_frames);
        atomic_store(&s_seed_end, s_last_seq + 1);
        atomic_store(&s_backlog_owed, true);
        s_capture_chunks = 0;
        /* Show the capture state here, before posting: record() sets the
         * same state when it accepts the turn, and replaces it with the
         * reason when it cannot (for example, Muse is not set up yet). */
        muse_state_set_mode(MUSE_MODE_LISTENING);
        muse_state_set_caption("LISTENING...");
        /* Never a press ahead of an owed release. A press the queue
         * refused opens no turn: drop the session and its seed, so no
         * stray release or stale pre-roll follows it. */
        if (!s_up_owed && post_ptt(MUSE_PTT_DOWN)) {
            ESP_LOGI(TAG, "speech started, pre-roll %.2fs", (double)s_seeded_frames / MUSE_AUDIO_RATE);
        } else {
            muse_wakeword_core_abort(&s_core);
            muse_voice_seed_preroll(NULL, 0);
            atomic_store(&s_backlog_owed, false);
            /* And take back the capture state shown above: no turn will
             * replace it, and auto-sleep waits for IDLE. */
            if (muse_state_mode(NULL) == MUSE_MODE_LISTENING) {
                muse_state_set_mode(MUSE_MODE_IDLE);
                muse_state_set_caption("%s", "");
            }
        }
    }
    /* A press noted since this tick's input was read (the voice side
     * consumed it during inference) has taken the turn over: the finger's
     * release ends it, so no synthetic release goes. The next tick sees
     * the press with the core already idle. */
    bool taken_over = atomic_load(&s_pending_down);
    if ((act & MUSE_WW_ACTION_POST_PTT_UP) && !taken_over && !post_ptt(MUSE_PTT_UP)) {
        s_up_owed = true;
    }
    if (act & MUSE_WW_ACTION_CONVERTED_TO_PTT) {
        ESP_LOGI(TAG, "the talk button took over");
    }
    if (act & MUSE_WW_ACTION_SUBMITTED) {
        ESP_LOGI(TAG, "wake: captured %.1fs, preroll %.1fs",
                 s_capture_chunks * (double)MUSE_AUDIO_CHUNK / MUSE_AUDIO_RATE,
                 (double)s_seeded_frames / MUSE_AUDIO_RATE);
    }
    if (act & MUSE_WW_ACTION_CANCELLED) {
        if (before == MUSE_WW_ARMED) {
            muse_state_set_caption("%s", "");   /* ours to clear; no churn beyond that */
            ESP_LOGI(TAG, "wake ignored (no speech followed)");
        } else {
            ESP_LOGI(TAG, "hands-free note dropped (listening turned off)");
        }
    }
}

/* Wake task only: turn the published desire flags into transitions
 * on the pre-roll ring, core, and runner. Outside init this is the one place
 * those objects are mutated, so no other task can race them. */
static void apply_requests(void)
{
#if CONFIG_MUSE_WAKEWORD_HOLO_MULTINET
    unsigned call_pause = atomic_load(&s_call_pause_request);
#endif
    bool ptt = s_ptt_turn, playback = s_playback;
#if CONFIG_MUSE_WAKEWORD_HOLO_MULTINET
    /* A saved opt-in must not load the pack while an early button call owns RAM. */
    if (ptt) ww_runner_set_suppressed(s_runner, true);
#endif
    if (s_enabled != s_applied_enabled) {
        bool on = s_enabled;
        if (on) {
            /* Re-enabled while a disable is still closing a capture:
             * let the core post its up/submit first, then reset. */
            if (muse_wakeword_core_state(&s_core) != MUSE_WW_IDLE) {
                muse_wakeword_input_t in = { 0 };
                tick(&in);
            }
#if !HOLO_CALL_TAP
            xStreamBufferReset(s_tap);   /* The call tap rejects old generations individually. */
#endif
            s_have_seq = false;          /* the chunks skipped while off weren't lost */
            muse_ww_ring_clear(&s_pre);
            muse_wakeword_core_reset(&s_core);   /* an owed release still goes */
            atomic_store(&s_pending_down, false);
            atomic_store(&s_pending_up, false);
            ww_runner_reset(s_runner);
        } else {
            muse_ww_ring_clear(&s_pre);
            /* The core closes an open capture on its next ticks with
             * enabled=false; the task keeps ticking until it is idle. */
        }
        ww_runner_set_listening(s_runner, on);
#if CONFIG_MUSE_WAKEWORD_HOLO_MULTINET
        s_runner_ok = ww_runner_ok(s_runner);
#endif
        s_applied_enabled = on;
        ESP_LOGI(TAG, "listening %s (runner=%s)", on ? "on" : "off", muse_wakeword_runner_kind());
    }
    if (s_turn_end_req) {
        s_turn_end_req = false;
        /* The turn is over on the voice side: close a capture still open
         * here (its release would be stray now) and forget an owed one.
         * An arming is a new session, not this turn's. */
        s_up_owed = false;
        muse_ww_state_t st = muse_wakeword_core_state(&s_core);
        if (st == MUSE_WW_CAPTURING || st == MUSE_WW_CAPTURING_PTT) {
            muse_wakeword_core_abort(&s_core);
            ESP_LOGI(TAG, "hands-free turn ended by the recorder");
        }
    }
    if (playback != s_applied_playback || ptt != s_applied_ptt_turn) {
        ww_runner_set_suppressed(s_runner, playback || ptt);
        if (playback != s_applied_playback || (s_applied_ptt_turn && !ptt)) {
            muse_ww_ring_clear(&s_pre);
        }
        if ((s_applied_playback && !playback) || (s_applied_ptt_turn && !ptt)) {
            ww_runner_reset(s_runner);
        }
#if CONFIG_MUSE_WAKEWORD_HOLO_MULTINET
        s_runner_ok = ww_runner_ok(s_runner);
#endif
        s_applied_playback = playback;
        s_applied_ptt_turn = ptt;
    }
#if CONFIG_MUSE_WAKEWORD_HOLO_MULTINET
    if (ptt && call_pause != atomic_load(&s_call_pause_ack)) {
        /* The owner has finished any inference, then synchronously released
         * the engine and model pack before publishing this generation. */
        atomic_store(&s_call_pause_ack, call_pause);
    }
#endif
}

static void snapshot_status(void)
{
    s_stats_snap = muse_wakeword_core_stats(&s_core);
    s_state_snap = (int)muse_wakeword_core_state(&s_core);
    bool ok = ww_runner_ok(s_runner);
    if (ok != s_runner_ok) {
        if (ok) {
            ESP_LOGI(TAG, "runner recovered");
        } else {
            ESP_LOGW(TAG, "runner stopped: not listening until it reloads");
        }
        s_runner_ok = ok;
    }
}

static muse_wakeword_input_t next_input(const int16_t *pcm)
{
    /* One suppression gate for the core: own-voice playback and a
     * physical turn both mean "discard wakes". Runner listening and
     * suppression were applied with the transitions above. */
    muse_wakeword_input_t in = {
        .voiced = muse_wakeword_energy_voiced(pcm, MUSE_AUDIO_CHUNK, MUSE_WAKEWORD_ENERGY_RMS_DEFAULT),
        /* Read and clear at once: a press noted in between must not be lost. */
        .ptt_down = atomic_exchange(&s_pending_down, false),
        .ptt_up = atomic_exchange(&s_pending_up, false),
        .playback = s_applied_playback || s_applied_ptt_turn,
        .enabled = s_applied_enabled,
    };
    in.event = ww_runner_feed(s_runner, pcm, MUSE_AUDIO_CHUNK);
#if CONFIG_MUSE_WAKEWORD_HOLO_MULTINET
    if (!s_train_saved && ww_runner_train_state(s_runner, NULL, NULL) == WW_TRAIN_DONE) {
        muse_settings_set_wakeword_variants(ww_runner_variants(s_runner));
        s_train_saved = true;
    }
#endif
    return in;
}

#if HOLO_CALL_TAP
typedef call_tap_item_t wake_tap_item_t;
#else
typedef muse_ww_chunk_t wake_tap_item_t;
#endif

static void process_tap(const wake_tap_item_t *queued)
{
#if HOLO_CALL_TAP
    if (queued->generation != atomic_load(&s_feed_generation) || !s_enabled || !s_applied_enabled ||
        s_ptt_turn || s_applied_ptt_turn || s_playback || s_applied_playback ||
        esp_timer_get_time() - queued->captured_us > CALL_TAP_MAX_US) return;
    const muse_ww_chunk_t *item = &queued->chunk;
    bool ready = ww_runner_ok(s_runner);
#else
    const muse_ww_chunk_t *item = queued;
#endif
    if (s_have_seq && item->seq != s_last_seq + 1) {
        /* The voice side dropped chunks while the tap was full: no seed
         * may span the gap or come from before it. */
        ESP_LOGW(TAG, "tap gap: audio dropped before chunk %" PRIu32, item->seq);
        if (muse_wakeword_core_gap(&s_core, &s_pre)) {
            muse_state_set_caption("%s", "");   /* the wake's prompt, as when no speech follows */
        }
        ww_runner_reset(s_runner);   /* nor the model's history */
    }
    s_have_seq = true;
    if (!s_applied_playback && !s_applied_ptt_turn) {
        muse_ww_ring_push(&s_pre, item->pcm, MUSE_AUDIO_CHUNK);
    }
    s_last_seq = item->seq;
    muse_wakeword_input_t in = next_input(item->pcm);
#if HOLO_CALL_TAP
    /* A pause or disable can race a detect() already in flight. Never
     * post a result from the session that just ended. */
    if (queued->generation != atomic_load(&s_feed_generation)) return;
    if (ready && ww_runner_ok(s_runner)) publish_detector_audio(queued);
#endif
    tick(&in);
    snapshot_status();
}

static void wake_task(void *arg)
{
    (void)arg;
    static wake_tap_item_t queued;
#if CONFIG_MUSE_WAKEWORD_HOLO_MULTINET
    s_started = true;   /* Calls now wait for us before allocating, including during first load. */
#endif
    for (;;) {
        apply_requests();
#if CONFIG_MUSE_WAKEWORD_HOLO_MULTINET
        ww_runner_retry_if_due(s_runner);
#endif
        /* A waiting wake ends on the clock too, whether or not audio came
         * meanwhile (a stalled tap, a reply playing): end it and its pre-roll. */
        if (muse_wakeword_core_state(&s_core) == MUSE_WW_ARMED &&
            esp_timer_get_time() - s_armed_us >= (int64_t)CONFIG_MUSE_WAKEWORD_START_TIMEOUT_MS * 1000 &&
            muse_wakeword_core_gap(&s_core, &s_pre)) {
            muse_state_set_caption("%s", "");
            ESP_LOGI(TAG, "wake ignored (no speech followed)");
        }
        /* The timeout keeps requests applied while the tap is dry. */
#if HOLO_CALL_TAP
        if (xQueueReceive(s_tap, &queued, pdMS_TO_TICKS(10)) != pdTRUE) {
#else
        if (xStreamBufferReceive(s_tap, &queued, ITEM_BYTES, pdMS_TO_TICKS(10)) != ITEM_BYTES) {
#endif
            /* Disabled mid-capture with the tap now dry: one silent
             * tick is what closes the synthetic hold. */
            if (!s_applied_enabled && muse_wakeword_core_state(&s_core) != MUSE_WW_IDLE) {
                muse_wakeword_input_t in = { 0 };
                tick(&in);
            } else if (s_up_owed && post_ptt(MUSE_PTT_UP)) {
                s_up_owed = false;   /* the tap is dry, but the release still goes */
            }
            snapshot_status();
            continue;
        }
        process_tap(&queued);
    }
}

esp_err_t muse_wakeword_init(QueueHandle_t queue)
{
    if (s_started) {
        return ESP_OK;
    }
    if (MUSE_AUDIO_RATE != 16000) {   /* runner front-end is 16 kHz only */
        ESP_LOGE(TAG, "audio rate %d is not the runner's 16000", MUSE_AUDIO_RATE);
        return ESP_ERR_NOT_SUPPORTED;
    }
    s_queue = queue;
#if HOLO_CALL_TAP
    s_tap = xQueueCreateWithCaps(CALL_TAP_CHUNKS, sizeof(call_tap_item_t), MUSE_BIG_CAPS);
#else
    s_tap = xStreamBufferCreateWithCaps(TAP_CHUNKS * ITEM_BYTES, ITEM_BYTES, MUSE_BIG_CAPS);
#endif
    s_hist_slots = heap_caps_malloc(MUSE_WAKEWORD_BACKLOG_CHUNKS * sizeof(*s_hist_slots), MUSE_BIG_CAPS);
    int16_t *pre_storage = heap_caps_malloc(PRE_FRAMES * sizeof(int16_t), MUSE_BIG_CAPS);
    s_snap = heap_caps_malloc(PRE_FRAMES * sizeof(int16_t), MUSE_BIG_CAPS);
    ww_config_t cfg = {
#if CONFIG_MUSE_WAKEWORD_HOLO_MULTINET
        .start_paused = true,   /* Only the worker may load MultiNet, even with a saved opt-in. */
#endif
        .sample_rate_hz = MUSE_AUDIO_RATE,
#if CONFIG_MUSE_WAKEWORD_SENSITIVITY_LOW
        .sensitivity = WW_SENSITIVITY_LOW,
#elif CONFIG_MUSE_WAKEWORD_SENSITIVITY_HIGH
        .sensitivity = WW_SENSITIVITY_HIGH,
#else
        .sensitivity = WW_SENSITIVITY_DEFAULT,
#endif
        .vad = WW_VAD_ENERGY,
    };
    s_runner = (s_tap && s_hist_slots && pre_storage && s_snap) ? ww_runner_create(&cfg) : NULL;
#if CONFIG_MUSE_WAKEWORD_HOLO_MULTINET
    ww_runner_set_variants(s_runner, muse_settings_wakeword_variants());
#endif
    if (!s_runner) {
        if (s_tap) {
#if HOLO_CALL_TAP
            vQueueDeleteWithCaps(s_tap);
#else
            vStreamBufferDeleteWithCaps(s_tap);
#endif
            s_tap = NULL;
        }
        free(s_hist_slots);
        s_hist_slots = NULL;
        free(pre_storage);
        free(s_snap);
        s_snap = NULL;
        ESP_LOGE(TAG, "no memory for wake word");
        return ESP_ERR_NO_MEM;
    }
    muse_ww_ring_init(&s_pre, pre_storage, PRE_FRAMES);
    muse_ww_history_init(&s_hist, s_hist_slots, MUSE_WAKEWORD_BACKLOG_CHUNKS);
    muse_wakeword_config_t core_cfg = {
        .start_timeout_chunks = muse_wakeword_ms_to_chunks(CONFIG_MUSE_WAKEWORD_START_TIMEOUT_MS),
        .end_silence_chunks = muse_wakeword_ms_to_chunks(CONFIG_MUSE_WAKEWORD_END_SILENCE_MS),
        .max_capture_chunks = muse_wakeword_ms_to_chunks(CONFIG_MUSE_WAKEWORD_MAX_CAPTURE_MS),
        .energy_endpointing = true,
    };
    muse_wakeword_core_init(&s_core, &core_cfg);
#if CONFIG_MUSE_WAKEWORD_HOLO_MULTINET
    s_enabled = muse_settings_wakeword_on();
    s_applied_enabled = false;
    s_runner_ok = false;
#else
    s_enabled = s_applied_enabled = muse_settings_wakeword_on();
    ww_runner_set_listening(s_runner, s_applied_enabled);
#endif
    if (xTaskCreatePinnedToCoreWithCaps(wake_task, "muse_wake", WAKE_TASK_STACK, NULL,
                                        WAKE_TASK_PRIO, NULL, MUSE_AUDIO_CORE,
                                        MUSE_BIG_CAPS) != pdPASS) {
        ESP_LOGE(TAG, "no memory for the wake task");
        ww_runner_destroy(s_runner);
        s_runner = NULL;
#if HOLO_CALL_TAP
        vQueueDeleteWithCaps(s_tap);
#else
        vStreamBufferDeleteWithCaps(s_tap);
#endif
        s_tap = NULL;
        muse_ww_history_init(&s_hist, NULL, 0);
        free(s_hist_slots);
        s_hist_slots = NULL;
        free(pre_storage);
        muse_ww_ring_init(&s_pre, NULL, 0);
        free(s_snap);
        s_snap = NULL;
        return ESP_ERR_NO_MEM;   /* s_started stays false: every hook no-ops */
    }
    s_started = true;
    ESP_LOGI(TAG, "wake word ready: runner=%s, listening %s", muse_wakeword_runner_kind(),
             s_enabled ? "on (saved opt-in)" : "off (Settings > Sound or wake.on turns it on)");
    return ESP_OK;
}

void muse_wakeword_status(muse_wakeword_status_t *out)
{
    if (!out) {
        return;
    }
    /* Diagnostic snapshot refreshed by the wake task; individual
     * fields are word-sized and may tear across one refresh. */
    *out = (muse_wakeword_status_t){
        .enabled = muse_wakeword_enabled(),
        .listening = muse_wakeword_listening(),
        .runner = muse_wakeword_runner_kind(),
        .state = s_state_snap,
        .wakes = s_stats_snap.wakes,
        .cancels = s_stats_snap.cancels,
        .submits = s_stats_snap.submits,
        .conversions = s_stats_snap.conversions,
        .suppressed_wakes = s_stats_snap.suppressed_wakes,
        .dropped_frames = s_tap_drops,
    };
}

#endif

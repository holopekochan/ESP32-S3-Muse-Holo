# SPDX-License-Identifier: Apache-2.0
"""GOOUUU call teardown, capture freshness and bounded audio replay with a fake clock."""
from pathlib import Path
import os
import shlex
import subprocess
import sys
import tempfile
import unittest

TESTS = Path(__file__).resolve().parent
sys.path.insert(0, str(TESTS))
from test_link_ota import function_source


class WakeRearm(unittest.TestCase):
    def test_second_wake_and_listening_evidence(self):
        src = (TESTS.parent / "components/muse/muse_wakeword_glue.c").read_text()
        core = TESTS.parent / "components/muse_wakeword"
        preamble = r'''
#include <assert.h>
#include <stdatomic.h>
#include <stdint.h>
#include <string.h>
#include "muse_wakeword.h"
#define HOLO_CALL_TAP 1
#define CONFIG_MUSE_BOARD_GOOUUU_S3_CAM_V15 1
#define CONFIG_MUSE_WAKEWORD_HOLO_MULTINET 1
#define CONFIG_MUSE_REALTIME_VOICE 1
#define ESP_LOGI(...) ((void)0)
#define ESP_LOGW(...) ((void)0)
#define pdTRUE 1
#define MUSE_AUDIO_CHUNK MUSE_WW_CHUNK_FRAMES
#define PRE_FRAMES 16000
enum { MUSE_PTT_DOWN, MUSE_PTT_UP, MUSE_WAKE_START_CALL, MUSE_MODE_IDLE, MUSE_MODE_LISTENING };
typedef struct { int type; bool synthetic; unsigned epoch, disables; int64_t at_us; } muse_input_event_t;
static int64_t now = 1000000;
static int64_t esp_timer_get_time(void) { return now; }
#define portENTER_CRITICAL(lock) ((void)0)
#define portEXIT_CRITICAL(lock) ((void)0)
static int s_tap=1, s_queue=2;
static ww_runner_t *s_runner;
static bool engine_ready=true, pause_during_detect;
void muse_wakeword_set_ptt_turn(bool active);
#define muse_state_nudge() ((void)0)
#define muse_settings_set_wakeword_on(on) ((void)0)
#define muse_settings_set_wakeword_variants(mask) ((void)0)
static volatile bool s_train_saved=true;
static int wakes, follows;
static atomic_bool s_started=true,s_enabled=true,s_applied_enabled=true,s_runner_ok=true;
static atomic_bool s_playback,s_applied_playback,s_ptt_turn,s_applied_ptt_turn,s_pending_down,s_pending_up;
static atomic_uint s_feed_generation=1,s_disables,s_seed_end;
static unsigned s_pcm_generation;
static int64_t s_last_pcm_us;
static muse_ww_history_t s_hist;
static muse_ww_chunk_t history[32];
static muse_ww_ring_t s_pre;
static int16_t pre[PRE_FRAMES],s_snap[PRE_FRAMES];
static muse_wakeword_core_t s_core;
static uint32_t s_last_seq,s_tap_drops,s_capture_chunks,s_arm_gen;
static size_t s_seeded_frames;
static int64_t s_armed_us;
static bool s_have_seq,s_up_owed;
static atomic_bool s_backlog_owed;
static int muse_input_call_epoch(void){return 9;}
static bool muse_voice_resting(void){return false;}
static void snapshot_status(void){s_runner_ok=ww_runner_ok(s_runner);}
#define muse_state_set_asleep(...) ((void)0)
#define muse_state_set_mode(...) ((void)0)
#define muse_state_set_caption(...) ((void)0)
#define muse_voice_seed_preroll(...) ((void)0)
#define muse_state_mode(...) MUSE_MODE_IDLE
static bool post_ptt(int t){return true;}
bool ww_runner_ok(ww_runner_t *r){return engine_ready;}
ww_train_state_t ww_runner_train_state(ww_runner_t *r,int *left,int *matched){return WW_TRAIN_IDLE;}
uint32_t ww_runner_variants(ww_runner_t *r){return 1;}
void ww_runner_reset(ww_runner_t *r){}
ww_event_t ww_runner_feed(ww_runner_t *r,const int16_t *pcm,size_t n){
    follows++;
    if(pause_during_detect)muse_wakeword_set_ptt_turn(true);
    return engine_ready && pcm[0]==1234 ? WW_EVENT_WAKE : WW_EVENT_NONE;
}
'''
        # Keep record layout and capacities identical to the production tap.
        preamble += src[src.index("enum { CALL_TAP_CHUNKS"):src.index("static QueueHandle_t s_tap;")]
        preamble += r'''
typedef call_tap_item_t wake_tap_item_t;
static call_tap_item_t queue[CALL_TAP_CHUNKS];
static unsigned head,count;
static unsigned uxQueueSpacesAvailable(int q){assert(q==s_tap);return CALL_TAP_CHUNKS-count;}
static int xQueueReceive(int q,void *out,int timeout) {
    assert(q==s_tap);
    if(!count)return 0;
    *(call_tap_item_t*)out=queue[head];head=(head+1)%CALL_TAP_CHUNKS;--count;return pdTRUE;
}
static int xQueueSend(int q,const void *in,int timeout) {
    if(q==s_queue){
        const muse_input_event_t *ev=in;
        assert(ev->type==MUSE_WAKE_START_CALL && ev->epoch==9 && ev->disables==s_disables);
        ++wakes;return pdTRUE;
    }
    assert(q==s_tap && count<CALL_TAP_CHUNKS);
    queue[(head+count++)%CALL_TAP_CHUNKS]=*(const call_tap_item_t*)in;return pdTRUE;
}
'''
        for signature in ("static bool fresh_detector_audio(", "static void publish_detector_audio(",
                          "bool muse_wakeword_listening(", "void muse_wakeword_set_ptt_turn(",
                          "void muse_wakeword_set_enabled(", "void muse_wakeword_set_playback(",
                          "void muse_wakeword_on_audio(", "static void tick(",
                          "static muse_wakeword_input_t next_input(", "static void process_tap("):
            preamble += "\n" + function_source(src, signature)
        main = r'''
static void capture(int16_t marker){
    int16_t pcm[MUSE_AUDIO_CHUNK]={0};pcm[0]=marker;
    muse_wakeword_on_audio(pcm,MUSE_AUDIO_CHUNK);
}
static void consume_all(void){
    call_tap_item_t item;while(xQueueReceive(s_tap,&item,0)==pdTRUE)process_tap(&item);
}
int main(void){
    muse_ww_history_init(&s_hist,history,32);
    muse_ww_ring_init(&s_pre,pre,PRE_FRAMES);
    muse_wakeword_core_init(&s_core,NULL);
    assert(!muse_wakeword_listening());
    capture(1234); consume_all();
    assert(wakes==1 && muse_wakeword_listening());
    now+=PCM_FRESH_US+1;assert(!muse_wakeword_listening());
    capture(1234);  /* queued in the first call generation */
    muse_wakeword_set_ptt_turn(true); s_applied_ptt_turn=true;engine_ready=false;
    capture(1234);consume_all();assert(wakes==1 && !muse_wakeword_listening());

    /* Remote ENDED releases the call suppression; the model is still loading. */
    muse_wakeword_set_ptt_turn(false);assert(!muse_wakeword_listening());
    for(int i=0;i<CALL_TAP_CHUNKS+30;i++){now+=20000;capture(i==2?1234:0);}
    assert(count==CALL_TAP_CHUNKS && s_tap_drops==30*MUSE_AUDIO_CHUNK);
    engine_ready=true;s_applied_ptt_turn=false;
    assert(!muse_wakeword_listening());  /* model up, but no current PCM consumed */
    call_tap_item_t oldest;xQueueReceive(s_tap,&oldest,0);process_tap(&oldest);
    assert(!muse_wakeword_listening());  /* replaying old input cannot light the indicator */
    capture(1234);consume_all();
    assert(wakes==2 && muse_wakeword_listening());

    capture(1234);now+=CALL_TAP_MAX_US+1;consume_all();
    assert(wakes==2 && !muse_wakeword_listening());
    engine_ready=false;capture(0);consume_all();assert(!muse_wakeword_listening());
    engine_ready=true;capture(0);consume_all();assert(muse_wakeword_listening());
    pause_during_detect=true;capture(1234);consume_all();
    assert(wakes==2 && !muse_wakeword_listening());
    pause_during_detect=false;muse_wakeword_set_ptt_turn(false);
    capture(0);consume_all();assert(muse_wakeword_listening());
    muse_wakeword_set_playback(true);muse_wakeword_set_playback(false);
    assert(!muse_wakeword_listening());
    capture(0);consume_all();assert(muse_wakeword_listening());
    muse_wakeword_set_enabled(false);muse_wakeword_set_enabled(true);
    assert(!muse_wakeword_listening() && s_disables==1);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "wake.c"
            path.write_text(preamble + main)
            exe = Path(tmp) / "wake"
            subprocess.run([*shlex.split(os.environ.get("CC", "cc")), "-std=c11", "-Wall", "-Werror",
                            "-I", str(core / "include"), str(path), str(core / "muse_wakeword_core.c"),
                            "-o", str(exe)], check=True)
            subprocess.run([str(exe)], check=True, timeout=5)

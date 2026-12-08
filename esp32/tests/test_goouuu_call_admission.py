# SPDX-License-Identifier: Apache-2.0
"""Exercise the real call/wake-task handoff with a deterministic scheduler."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile
import unittest

TESTS = Path(__file__).resolve().parent
sys.path.insert(0, str(TESTS))
from test_link_ota import function_source


class CallAdmission(unittest.TestCase):
    def test_owner_acknowledges_release_for_each_call(self):
        glue = (TESTS.parent / "components/muse/muse_wakeword_glue.c").read_text()
        self.assertIn(".start_paused = true", function_source(glue, "esp_err_t muse_wakeword_init("))
        src = r'''
#include <assert.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#define CONFIG_MUSE_WAKEWORD_HOLO_MULTINET 1
#define ESP_LOGI(...) ((void)0)
#define ESP_LOGW(...) ((void)0)
#define pdMS_TO_TICKS(ms) (ms)
typedef int muse_ww_state_t;
typedef struct { int unused; } muse_wakeword_input_t;
enum { MUSE_WW_IDLE, MUSE_WW_CAPTURING, MUSE_WW_CAPTURING_PTT };
static atomic_uint s_call_pause_request, s_call_pause_ack;
static atomic_bool s_started, s_ptt_turn, s_pending_down, s_pending_up;
static bool s_applied_ptt_turn, s_playback, s_applied_playback, s_enabled, s_applied_enabled;
static bool s_turn_end_req, s_up_owed, s_have_seq, s_runner_ok;
static int s_core, s_pre, s_tap, s_runner;
static bool listening, suppressed, loaded, schedule_owner;
static int loads, releases, waits;
static int64_t now;
static int64_t esp_timer_get_time(void) { return now; }
static void apply_requests(void);
static void vTaskDelay(int ticks) {
    now += ticks * 1000;
    ++waits;
    if (schedule_owner) apply_requests();
}
static void update_model(void) {
    if (listening && !suppressed && !loaded) { ++loads; loaded = true; }
    if ((!listening || suppressed) && loaded) {
        assert(s_call_pause_request != s_call_pause_ack);
        ++releases;
        loaded = false;
    }
}
static void ww_runner_set_suppressed(int r, bool on) { suppressed = on; update_model(); }
static void ww_runner_set_listening(int r, bool on) { listening = on; update_model(); }
static bool ww_runner_ok(int r) { return loaded || !listening || suppressed; }
static void ww_runner_reset(int r) {}
static void ww_runner_abort_training(int r) { (void)r; }
static int muse_wakeword_core_state(int *c) { return MUSE_WW_IDLE; }
static void tick(muse_wakeword_input_t *in) {}
static void xStreamBufferReset(int tap) {}
static void muse_ww_ring_clear(int *r) {}
static void muse_wakeword_core_reset(int *core) {}
static void muse_wakeword_core_abort(int *core) {}
'''
        for signature in ("void muse_wakeword_set_ptt_turn(", "bool muse_wakeword_pause_for_call(",
                          "static void apply_requests("):
            src += "\n" + function_source(glue, signature)
        src += r'''
int main(void) {
    // Saved-on, but a physical call starts before the wake worker exists.
    s_enabled = true;
    assert(muse_wakeword_pause_for_call());
    s_started = true;
    apply_requests();
    assert(s_call_pause_ack == s_call_pause_request && !loaded && !loads);
    muse_wakeword_set_ptt_turn(false);
    apply_requests();
    assert(loaded && loads == 1);

    // A stopped worker cannot acknowledge a fresh call using its previous ACK.
    assert(!muse_wakeword_pause_for_call());
    assert(now >= 3000000 && !s_ptt_turn && loaded && !releases);

    // Deliver a fresh request to its owner while the caller yields.
    schedule_owner = true;
    int before = waits;
    assert(muse_wakeword_pause_for_call());
    assert(waits > before && !loaded && releases == 1);
    assert(s_call_pause_ack == s_call_pause_request);
    apply_requests();
    assert(!loaded && loads == 1);
    muse_wakeword_set_ptt_turn(false);
    apply_requests();
    assert(loaded && loads == 2);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            c = Path(tmp) / "call_pause.c"
            binary = Path(tmp) / "call_pause"
            c.write_text(src)
            subprocess.run([*shlex.split(os.environ.get("CC", "cc")), "-std=c11", "-Wall", "-Wextra",
                            "-Werror", "-Wno-unused-parameter", str(c), "-o", str(binary)], check=True)
            subprocess.run([str(binary)], check=True, timeout=5)


if __name__ == "__main__":
    unittest.main()

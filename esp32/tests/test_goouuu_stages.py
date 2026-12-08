# SPDX-License-Identifier: Apache-2.0
"""Run the firmware's opt-in GOOUUU recorder with a transactional, fault-injectable NVS."""

from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
COMP = ROOT / "components/muse_restart"

HARNESS = r'''
#include <assert.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef int nvs_handle_t;
typedef int esp_err_t;
typedef int StaticSemaphore_t;
typedef int *SemaphoreHandle_t;
enum { ESP_OK = 0, ESP_ERR_NVS_NOT_FOUND = 1, NVS_READWRITE = 1,
       MALLOC_CAP_INTERNAL = 1, MALLOC_CAP_8BIT = 2, MALLOC_CAP_SPIRAM = 4, pdTRUE = 1 };
#define pdMS_TO_TICKS(x) (x)
static int disk_len, pending_len, attempts, lock_busy, fail_open, fail_commit;
static uint8_t disk[128], pending[128];
static char logs[3000];
static void log_msg(const char *tag, const char *fmt, ...) {
    (void)tag;
    size_t n = strlen(logs);
    va_list args;
    va_start(args, fmt);
    vsnprintf(logs+n, sizeof(logs)-n, fmt, args);
    va_end(args);
}
#define ESP_LOGE log_msg
#define ESP_LOGW log_msg
#define ESP_LOGI log_msg
static nvs_handle_t nvs_open(const char *ns, int mode, nvs_handle_t *h) {
    assert(!strcmp(ns,"goo_diag") && mode == NVS_READWRITE); *h = 1; return fail_open;
}
static int nvs_get_blob(nvs_handle_t h, const char *key, void *dst, size_t *n) {
    assert(h && !strcmp(key,"stage")); if (!disk_len) return ESP_ERR_NVS_NOT_FOUND;
    if ((size_t)disk_len > *n) return -1;
    *n = disk_len; memcpy(dst,disk,*n); return ESP_OK;
}
static int nvs_set_blob(nvs_handle_t h, const char *k, const void *src, size_t n) {
    assert(h && !strcmp(k,"stage") && n <= sizeof(pending)); pending_len=n;
    memcpy(pending,src,n); return ESP_OK;
}
static int nvs_erase_key(nvs_handle_t h, const char *k) {
    assert(h && !strcmp(k,"stage")); pending_len=0; return ESP_OK;
}
static int nvs_commit(nvs_handle_t h) {
    assert(h); ++attempts;
    if (fail_commit) return -1;
    disk_len=pending_len; memcpy(disk,pending,disk_len); return ESP_OK;
}
static unsigned heap_caps_get_free_size(unsigned caps) { return 1000+caps; }
static unsigned heap_caps_get_largest_free_block(unsigned caps) { return 100+caps; }
static SemaphoreHandle_t xSemaphoreCreateMutexStatic(StaticSemaphore_t *lock) { return lock; }
static int xSemaphoreTake(SemaphoreHandle_t lock, unsigned timeout) {
    assert(lock && timeout <= 100); return !lock_busy;
}
static void xSemaphoreGive(SemaphoreHandle_t lock) { assert(lock); }

#include "goouuu_diag.c"

static void restart(void) {
    handle=0; mutex=NULL; atomic_store(&reached,0); writes=0; record_present=false;
    fail_open=fail_commit=lock_busy=0; attempts=0; logs[0]=0;
}
int main(void) {
    goouuu_diag_boot();
    assert(strstr(logs,"no previous") && !attempts && !goouuu_diag_previous_radio_interrupted());
    goouuu_diag_note(GOO_WIFI_INIT);
    goouuu_diag_note(GOO_MODEL_LOAD);
    for (int i=0;i<1000;i++) goouuu_diag_note(GOO_MODEL_LOAD);
    assert(attempts==2 && disk_len==28);
    fail_commit=1; goouuu_diag_note(GOO_MODEL_CREATE);  // interrupted update
    restart(); goouuu_diag_boot();
    assert(strstr(logs,"previous last=model-load-enter") && strstr(logs,"wifi-init-enter"));
    assert(strstr(logs,"1003/103") && strstr(logs,"1004/104") && !strstr(logs,"engine-create-enter"));
    goouuu_diag_note(GOO_BUTTON_CALL); assert(!goouuu_diag_speaker_pending());
    goouuu_diag_note(GOO_CALL_READY); assert(goouuu_diag_speaker_pending());
    goouuu_diag_note(GOO_SPEAKER_WRITTEN); assert(!goouuu_diag_speaker_pending());
    int calls=attempts;
    for (int i=0;i<500;i++) goouuu_diag_note(GOO_SPEAKER_WRITTEN);
    assert(attempts==calls);
    goouuu_diag_call_ended(false); assert(disk_len && !goouuu_diag_speaker_pending());
    goouuu_diag_note(GOO_BUTTON_CALL); assert(!goouuu_diag_speaker_pending());
    goouuu_diag_note(GOO_CALL_READY); assert(goouuu_diag_speaker_pending());
    goouuu_diag_call_ended(true); assert(!disk_len);
    for (int i=0;i<500;i++) {
        goouuu_diag_note(GOO_BUTTON_CALL); goouuu_diag_note(GOO_CALL_READY); goouuu_diag_call_ended(true);
    }
    assert(attempts<=32);
    restart(); fail_open=1; goouuu_diag_boot(); goouuu_diag_note(GOO_MODEL_LOAD);
    assert(!attempts && !goouuu_diag_speaker_pending());
    restart(); goouuu_diag_boot(); lock_busy=1; goouuu_diag_note(GOO_WIFI_INIT);
    assert(!attempts); lock_busy=0; goouuu_diag_note(GOO_WIFI_INIT); assert(attempts==1);
    goouuu_diag_note(GOO_WIFI_RADIO_START);
    goouuu_diag_note(GOO_UI_READY);  // last stage need not be the radio checkpoint
    assert(!goouuu_diag_previous_radio_interrupted());
    restart(); goouuu_diag_boot();
    assert(!attempts && goouuu_diag_previous_radio_interrupted());
    goouuu_diag_note(GOO_WIFI_RADIO_START); goouuu_diag_note(GOO_WIFI_RADIO_READY);
    assert(goouuu_diag_previous_radio_interrupted());
    restart(); goouuu_diag_boot();
    assert(!attempts && !goouuu_diag_previous_radio_interrupted());
    goouuu_diag_note(GOO_WIFI_RADIO_READY);   // return only is not an interruption
    restart(); goouuu_diag_boot(); assert(!goouuu_diag_previous_radio_interrupted());
    goouuu_diag_note(GOO_WIFI_RADIO_START);
    restart(); fail_open=1; goouuu_diag_boot();
    assert(!attempts && !goouuu_diag_previous_radio_interrupted());
}
'''


class GoouuuStages(unittest.TestCase):
    def test_persistence_wear_limit_and_interrupted_write(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "freertos").mkdir()
            for header in ("esp_heap_caps.h", "esp_log.h", "freertos/FreeRTOS.h", "freertos/semphr.h", "nvs.h"):
                (root / header).touch()
            source = root / "test.c"
            source.write_text(HARNESS)
            binary = root / "test"
            subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-I", str(root), "-I", str(COMP),
                            "-I", str(COMP/"include"), str(source), "-o", str(binary)], check=True)
            subprocess.run([str(binary)], check=True)

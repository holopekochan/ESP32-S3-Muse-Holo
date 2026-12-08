# SPDX-License-Identifier: Apache-2.0
"""Run both board startup paths against a deterministic driver and task scheduler."""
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


class RadioStartup(unittest.TestCase):
    def test_driver_ownership_start_backoff_and_readiness(self):
        code = (TESTS.parent / "main/wifi_mgr.c").read_text()
        host = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <setjmp.h>
typedef int esp_err_t;
typedef unsigned TickType_t;
typedef unsigned char StackType_t;
typedef int StaticTask_t;
typedef void *TaskHandle_t;
typedef int wifi_init_config_t;
typedef struct {char cc[3];unsigned schan,nchan,policy;} wifi_country_t;
enum { ESP_OK, ESP_FAIL, WIFI_PS_MIN_MODEM, WIFI_PS_NONE, WIFI_IF_STA, GOO_WIFI_RADIO_READY,
       GOO_WIFI_RADIO_START, GOO_WIFI_DRIVER_READY, WIFI_STORAGE_RAM,WIFI_MODE_STA,
       WIFI_COUNTRY_POLICY_MANUAL, WIFI_EVENT, ESP_EVENT_ANY_ID, IP_EVENT, IP_EVENT_STA_GOT_IP };
#define SOC_WIFI_SUPPORT_5G 0
#define CONFIG_HOMEHUB_WIFI_MIN_MODEM 1
#define CONFIG_MUSE_GOOUUU_STAGE_DIAGNOSTICS CONFIG_MUSE_BOARD_GOOUUU_S3_CAM_V15
#define ESP_ERROR_CHECK(x) assert((x)==ESP_OK)
#define ESP_LOGW(...) ((void)0)
#define ESP_LOGI(...) ((void)0)
#define pdMS_TO_TICKS(ms) (ms)
#define configASSERT(x) assert(x)
#define RECONNECT_BACKOFF_MIN_MS 1000
#define pdFALSE 0
#define WIFI_INIT_CONFIG_DEFAULT() 0
static atomic_bool s_driver_claimed,s_inited;
static void *s_events,*s_scan_mutex,*s_cache_mutex,*s_reconnect_timer,*s_sta_netif;
static int s_reconnect_storage,driver_calls,starts,workers,stages_ready,attempted,notifications,power_calls;
static int failures,ps_error;
static bool interrupted,blank,worker_mode;
static unsigned ticks,delays[20],delay_count,start_at;
static void (*worker)(void *);
static jmp_buf worker_return;
void wifi_mgr_init(void);
#define xEventGroupCreate() ((void*)1)
#define xSemaphoreCreateMutex() ((void*)2)
#define xTimerCreateStatic(...) ((void*)&s_reconnect_storage)
#define esp_netif_init() ESP_OK
#define esp_event_loop_create_default() ESP_OK
#define esp_netif_create_default_wifi_sta() ((void*)3)
#define esp_event_handler_instance_register(...) ESP_OK
#define esp_wifi_set_storage(...) ESP_OK
#define esp_wifi_set_mode(...) ESP_OK
#define esp_wifi_set_country(country) ((void)(country),ESP_OK)
#define esp_wifi_get_mac(iface,mac) ((void)(mac), ESP_OK)
static int esp_wifi_init(const wifi_init_config_t *cfg){
    ++driver_calls;assert(driver_calls==1);
#if CONFIG_MUSE_BOARD_GOOUUU_S3_CAM_V15
    wifi_mgr_init();  /* concurrent reader reaches init before driver setup returns */
#endif
    return ESP_OK;
}
static int esp_wifi_set_ps(int mode){assert(mode==WIFI_PS_MIN_MODEM);++power_calls;return ps_error;}
static __attribute__((unused)) int esp_wifi_set_max_tx_power(int p){(void)p;return ESP_OK;}
static int esp_wifi_start(void){
#if CONFIG_MUSE_BOARD_GOOUUU_S3_CAM_V15
    assert(blank && attempted==starts+1);
#endif
    return ++starts<=failures ? ESP_FAIL : ESP_OK;
}
#if CONFIG_MUSE_BOARD_GOOUUU_S3_CAM_V15
static void goouuu_backlight_wifi_start(bool on){assert(blank!=on);blank=on;}
static bool goouuu_diag_previous_radio_interrupted(void){return interrupted;}
static void goouuu_diag_note(int stage){
    if(stage==GOO_WIFI_RADIO_START)++attempted;
    if(stage==GOO_WIFI_RADIO_READY)++stages_ready;
}
static void muse_wifi_apply(void){assert(s_inited && !blank);++notifications;}
static void *xTaskCreateStatic(void (*fn)(void*),const char*n,size_t size,void *a,
                              int pri,StackType_t*stack,StaticTask_t*t){
    assert(!workers++);worker=fn;return t;
}
static unsigned xTaskGetTickCount(void){return ticks;}
static void vTaskDelay(unsigned n){
    ticks+=n;
    if(worker_mode){assert(!blank && delay_count<20);delays[delay_count++]=n;wifi_mgr_init();}
    else if(start_at && ticks>=start_at)s_inited=true;
}
static void vTaskDelete(void *t){longjmp(worker_return,1);}
#endif
'''
        host += "\n#if CONFIG_MUSE_BOARD_GOOUUU_S3_CAM_V15\n"
        host += function_source(code, "static void goouuu_radio_task(") + "\n"
        host += function_source(code, "static bool goouuu_wait_for_radio(") + "\n#endif\n"
        host += function_source(code, "void wifi_mgr_init(")
        host += r'''
int main(int argc,char **argv){
#if CONFIG_MUSE_BOARD_GOOUUU_S3_CAM_V15
    interrupted=atoi(argv[1]);failures=atoi(argv[2]);ps_error=failures?ESP_FAIL:ESP_OK;
    wifi_mgr_init();wifi_mgr_init();assert(workers==1 && !s_inited && !starts);
    worker_mode=true;
    if(!setjmp(worker_return))worker(NULL);
    assert(driver_calls==1 && starts==failures+1 && s_inited && !blank);
    assert(delay_count==(unsigned)starts && delays[0]==(interrupted?5000:1000));
    const unsigned expected[]={2000,4000,8000,16000,30000,30000,30000,30000};
    for(unsigned i=1;i<delay_count;i++)assert(delays[i]==expected[i-1]);
    assert(stages_ready==1 && power_calls==1 && notifications==1);
    wifi_mgr_init();assert(workers==1 && driver_calls==1);
    worker_mode=false;s_inited=false;ticks=0;
    assert(!goouuu_wait_for_radio(ticks,73) && ticks==73);
    ticks=0;start_at=60;assert(goouuu_wait_for_radio(ticks,500) && ticks<500);
#else
    wifi_mgr_init();wifi_mgr_init();
    assert(s_inited && driver_calls==1 && starts==1 && !workers && power_calls==1);
#endif
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            path=Path(tmp)/"wifi.c"
            path.write_text(host)
            for board in (0,1):
                exe=Path(tmp)/f"wifi-{board}"
                subprocess.run([*shlex.split(os.environ.get("CC","cc")), "-std=c11", "-Wall",
                                "-Wno-unused-variable", "-Werror", f"-DCONFIG_MUSE_BOARD_GOOUUU_S3_CAM_V15={board}",
                                str(path), "-o", str(exe)],check=True)
                for old, failures in ((0,0),(1,8)):
                    subprocess.run([str(exe),str(old),str(failures)],check=True,timeout=5)
        scan=function_source(code,"int wifi_mgr_scan(")
        self.assertIn("if (!s_inited) return -1;",scan)
        connect=function_source(code,"bool wifi_mgr_connect(")
        self.assertIn("goouuu_wait_for_radio(started, timeout_ticks)", connect)

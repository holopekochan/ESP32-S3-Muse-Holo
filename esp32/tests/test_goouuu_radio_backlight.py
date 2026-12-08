# SPDX-License-Identifier: Apache-2.0
"""GOOUUU backlight sequencing at the native radio start boundary."""
from pathlib import Path
import shlex
import os
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class RadioBacklight(unittest.TestCase):
    def test_radio_holds_latest_brightness_without_starting_hardware(self):
        with tempfile.TemporaryDirectory() as temporary:
            tmp = Path(temporary)
            headers = {
                "esp_err.h": "#define ESP_OK 0\ntypedef int esp_err_t;\n",
                "driver/gpio.h": "#define GPIO_NUM_38 38\n",
                "esp_log.h": "#define ESP_LOGW(tag, fmt, ...) ((void)0)\n"
                             "void record_light(unsigned);\n"
                             "#define ESP_LOGI(tag, fmt, duty) record_light(duty)\n",
                "freertos/FreeRTOS.h": "",
                "freertos/task.h": "void vTaskDelay(int ticks);\n",
                "driver/ledc.h": """
#define LEDC_LOW_SPEED_MODE 0
#define LEDC_CHANNEL_1 1
#define LEDC_TIMER_1 1
#define LEDC_TIMER_10_BIT 10
#define LEDC_AUTO_CLK 1
typedef struct { int speed_mode, duty_resolution, timer_num, freq_hz, clk_cfg; } ledc_timer_config_t;
typedef struct { int gpio_num, speed_mode, channel, timer_sel, duty; } ledc_channel_config_t;
int ledc_timer_config(const ledc_timer_config_t *);
int ledc_channel_config(const ledc_channel_config_t *);
int ledc_set_duty_and_update(int, int, unsigned, int);
int ledc_set_duty(int, int, unsigned);
int ledc_update_duty(int, int);
""",
            }
            for name, body in headers.items():
                path = tmp / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text("#pragma once\n" + body)
            harness = tmp / "test.c"
            harness.write_text("""
#include <assert.h>
#include <string.h>
#include "goouuu_backlight.h"
#include "driver/ledc.h"
static int timers, channels, updates, fail_set, fail_update, confirmations;
static unsigned pending, duty;
void record_light(unsigned value) { assert(value && value==duty); ++confirmations; }
void vTaskDelay(int ticks) { (void)ticks; }
int ledc_timer_config(const ledc_timer_config_t *t) {
    assert(t->timer_num == 1 && t->freq_hz == 20000 && t->duty_resolution == 10);
    ++timers; return 0;
}
int ledc_channel_config(const ledc_channel_config_t *c) {
    assert(c->gpio_num == 38 && c->channel == 1 && c->timer_sel == 1 && c->duty == 0);
    ++channels; return 0;
}
int ledc_set_duty_and_update(int mode, int ch, unsigned value, int hpoint) {
    (void)mode; (void)ch; (void)value; (void)hpoint;
    return -1; /* ESP-IDF 6.0.3 when no LEDC fade service was installed. */
}
int ledc_set_duty(int mode, int ch, unsigned value) {
    assert(channels && mode == 0 && ch == 1 && value <= 1023);
    if (fail_set) return -1;
    pending=value; return 0;
}
int ledc_update_duty(int mode, int ch) {
    assert(channels && mode == 0 && ch == 1);
    ++updates;
    if (fail_update) return -1;
    duty=pending; return 0;
}
int main(int argc, char **argv) {
    assert(argc==2);
    if (!strcmp(argv[1],"offline")) {
        assert(goouuu_backlight_start()==0 && !duty);
        goouuu_backlight_set(70);
        assert(updates==1 && duty==716);
        fail_set=1; goouuu_backlight_set(80);
        assert(updates==1 && duty==716);
        fail_set=0; fail_update=1; goouuu_backlight_set(80);
        assert(updates==2 && duty==716);
        fail_update=0; goouuu_backlight_set(80);
        assert(updates==3 && duty==818 && confirmations==1);
        return 0;
    }
    assert(!strcmp(argv[1],"hold"));
    goouuu_backlight_wifi_start(true);
    goouuu_backlight_wifi_start(false);
    goouuu_backlight_set(80);
    assert(!timers && !channels && !updates);
    goouuu_backlight_wifi_start(true);
    assert(goouuu_backlight_start()==0 && timers==1 && channels==1 && !updates);
    goouuu_backlight_set(60);
    assert(!updates);
    goouuu_backlight_wifi_start(false);
    assert(updates==1 && duty==613);
    goouuu_backlight_wifi_start(true);
    assert(updates==2 && !duty);
    goouuu_backlight_set(30);
    goouuu_backlight_set(75);
    assert(updates==2 && !duty);
    goouuu_backlight_wifi_start(false);
    assert(updates==3 && duty==767);
    goouuu_backlight_wifi_start(true);
    goouuu_backlight_set(0);
    goouuu_backlight_wifi_start(false);
    assert(updates==4 && !duty && confirmations==1);
    return 0;
}
""")
            board = ROOT / "components/muse/boards"
            binary = tmp / "test"
            subprocess.run([*shlex.split(os.getenv("CC", "cc")), "-std=c11", "-Wall", "-Wextra",
                            "-Werror", "-DCONFIG_MUSE_GOOUUU_STAGE_DIAGNOSTICS=1", "-I", str(tmp), "-I", str(board), str(harness),
                            str(board / "goouuu_backlight.c"), "-o", str(binary)], check=True)
            for scenario in ("offline", "hold"):
                with self.subTest(scenario=scenario):
                    subprocess.run([str(binary), scenario], check=True)


if __name__ == "__main__":
    unittest.main()

// SPDX-License-Identifier: Apache-2.0
#include "goouuu_backlight.h"

#include <stdatomic.h>
#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif
#include "driver/ledc.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static atomic_flag lock = ATOMIC_FLAG_INIT;
static bool ready, radio_starting;
static unsigned requested_duty, applied_duty;
#if CONFIG_MUSE_GOOUUU_STAGE_DIAGNOSTICS
static bool first_light_logged;
#endif

/* UI and Link boot on separate tasks. Keep publishing a setting and applying
 * its PWM duty in order; the lock is never held across esp_wifi_start(). */
static void take_lock(void)
{
    while (atomic_flag_test_and_set(&lock)) vTaskDelay(1);
}

static void apply_and_unlock(void)
{
    unsigned duty = radio_starting ? 0 : requested_duty;
    if (ready && duty != applied_duty) {
        /* The combined duty API requires the LEDC fade service in IDF 6.0.
         * Our lock already serializes the ordinary two-step PWM update. */
        esp_err_t err = ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_1, duty);
        if (err == ESP_OK) err = ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_1);
        if (err == ESP_OK) {
            applied_duty = duty;
#if CONFIG_MUSE_GOOUUU_STAGE_DIAGNOSTICS
            if (duty && !first_light_logged) {
                first_light_logged = true;
                ESP_LOGI("goouuu", "backlight PWM applied: %u/1023", duty);
            }
#endif
        } else {
            ESP_LOGW("goouuu", "backlight PWM failed (%d)", (int)err);
        }
    }
    atomic_flag_clear(&lock);
}

esp_err_t goouuu_backlight_start(void)
{
    /* Timer/channel 0 belong to the on-demand camera XCLK. */
    const ledc_timer_config_t timer = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .duty_resolution = LEDC_TIMER_10_BIT,
        .timer_num = LEDC_TIMER_1,
        .freq_hz = 20000,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    const ledc_channel_config_t channel = {
        .gpio_num = GOOUUU_LCD_BL,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = LEDC_CHANNEL_1,
        .timer_sel = LEDC_TIMER_1,
        .duty = 0,
    };
    esp_err_t err = ledc_timer_config(&timer);
    if (err == ESP_OK) err = ledc_channel_config(&channel);
    if (err == ESP_OK) {
        take_lock();
        ready = true;
        applied_duty = 0;
        apply_and_unlock();
    }
    return err;
}

void goouuu_backlight_set(int percent)
{
    take_lock();
    /* Cap max PWM to ~35% (360/1023) to keep the GOOUUU 3.3V LDO cool
     * during simultaneous Wi-Fi RF TX, audio, and hot reboots. */
    requested_duty = (unsigned)(percent < 0 ? 0 : percent > 100 ? 100 : percent) * 360 / 100;
    apply_and_unlock();
}

void goouuu_backlight_wifi_start(bool starting)
{
    take_lock();
    radio_starting = starting;
    apply_and_unlock();
}

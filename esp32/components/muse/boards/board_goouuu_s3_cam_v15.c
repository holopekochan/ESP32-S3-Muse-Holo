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

/*
 * GOOUUU ESP32-S3-CAM V1.5 with the V2 voice carrier. SW2 and SW3 are
 * BUTTON1 and BUTTON2 in the carrier schematic. USB-down portrait geometry
 * and panel timing were measured in ESP32-S3-TEST, examples/wifi_camera.
 */
#include "goouuu_backlight.h"
#include "driver/spi_master.h"
#include "esp_check.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_st7789.h"
#include "esp_lv_adapter.h"
#include "goouuu_audio.h"
#if CONFIG_MUSE_GOOUUU_CAMERA
#include "goouuu_camera.h"
#endif
#include "muse_board.h"
#include "muse_mem.h"

#define LCD_WIDTH       240
#define LCD_HEIGHT      320
#define LCD_DRAW_ROWS   12
#define LCD_SCLK        GPIO_NUM_19
#define LCD_MOSI        GPIO_NUM_20
#define LCD_CS          GPIO_NUM_45
#define LCD_DC          GPIO_NUM_47
#define LCD_RST         GPIO_NUM_21
#define SW2_SETUP       GPIO_NUM_0
#define SW3_TALK        GPIO_NUM_46

static const char *TAG = "goouuu";
static muse_gpio_button_t talk_button;
static muse_gpio_button_t setup_button;
static esp_lcd_panel_handle_t panel;

static esp_err_t init(void)
{
    ESP_RETURN_ON_ERROR(muse_gpio_button_init(&talk_button, SW3_TALK), TAG, "SW3");
    ESP_RETURN_ON_ERROR(muse_gpio_button_init(&setup_button, SW2_SETUP), TAG, "SW2");
#if CONFIG_MUSE_GOOUUU_CAMERA
    goouuu_camera_register();
#endif
    return ESP_OK;
}

static esp_err_t start_panel(esp_lcd_panel_io_handle_t *io)
{
    const spi_bus_config_t bus = {
        .sclk_io_num = LCD_SCLK, .mosi_io_num = LCD_MOSI,
        .miso_io_num = -1, .quadwp_io_num = -1, .quadhd_io_num = -1,
        .max_transfer_sz = LCD_WIDTH * LCD_DRAW_ROWS * sizeof(uint16_t),
    };
    const esp_lcd_panel_io_spi_config_t spi = {
        .cs_gpio_num = LCD_CS, .dc_gpio_num = LCD_DC,
        .pclk_hz = 20 * 1000 * 1000, .spi_mode = 0,
        .trans_queue_depth = 2, .lcd_cmd_bits = 8, .lcd_param_bits = 8,
    };
    const esp_lcd_panel_dev_config_t device = {
        .reset_gpio_num = LCD_RST,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .data_endian = LCD_RGB_DATA_ENDIAN_BIG,
        .bits_per_pixel = 16,
    };
    ESP_RETURN_ON_ERROR(goouuu_backlight_start(), TAG, "backlight");
    ESP_RETURN_ON_ERROR(spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_CH_AUTO), TAG, "display bus");
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_spi(SPI2_HOST, &spi, io), TAG, "display SPI");
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_st7789(*io, &device, &panel), TAG, "ST7789");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_reset(panel), TAG, "panel reset");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(panel), TAG, "panel init");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_swap_xy(panel, false), TAG, "portrait");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_mirror(panel, false, false), TAG, "portrait orientation");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_invert_color(panel, true), TAG, "inversion");
    return esp_lcd_panel_disp_on_off(panel, true);
}

#if CONFIG_MUSE_GOOUUU_PAUSE_LCD_DURING_AUDIO
static void refresh_when_quiet(lv_timer_t *timer)
{
    /* LVGL keeps its invalidated areas until its usual refresh consumes them.
     * Returning before the normal callback pauses itself keeps the timer armed. */
    if (!goouuu_speaker_playback_active()) lv_display_refr_timer(timer);
}
#endif

static lv_display_t *display_start(lv_indev_t **touch)
{
    *touch = NULL;
    esp_lcd_panel_io_handle_t io = NULL;
    if (start_panel(&io) != ESP_OK) {
        return NULL;
    }
    esp_lv_adapter_config_t adapter = ESP_LV_ADAPTER_DEFAULT_CONFIG();
    adapter.task_core_id = MUSE_UI_CORE;
    adapter.task_priority = MUSE_UI_PRIORITY;
    if (esp_lv_adapter_init(&adapter) != ESP_OK) {
        return NULL;
    }
    const esp_lv_adapter_display_config_t config = {
        .panel = panel,
        .panel_io = io,
        .profile = {
            .interface = ESP_LV_ADAPTER_PANEL_IF_OTHER,
            .rotation = ESP_LV_ADAPTER_ROTATE_0,
            .hor_res = LCD_WIDTH,
            .ver_res = LCD_HEIGHT,
            .buffer_height = LCD_DRAW_ROWS,
            .use_psram = false,
            .require_double_buffer = true,
        },
        .tear_avoid_mode = ESP_LV_ADAPTER_TEAR_AVOID_MODE_NONE,
    };
    lv_display_t *display = esp_lv_adapter_register_display(&config);
    if (!display) return NULL;
#if CONFIG_MUSE_GOOUUU_PAUSE_LCD_DURING_AUDIO
    lv_timer_t *refresh = lv_display_get_refr_timer(display);
    if (!refresh) return NULL;
    lv_timer_set_cb(refresh, refresh_when_quiet);
#endif
    if (esp_lv_adapter_start() != ESP_OK) {
        return NULL;
    }
    return display;
}

static bool display_lock(int timeout_ms)
{
    return esp_lv_adapter_lock(timeout_ms) == ESP_OK;
}

static void safe_display_off(void)
{
    muse_board_pin_hold(GOOUUU_LCD_BL, 0);
}

static void panel_sleep(bool sleep)
{
    esp_lcd_panel_disp_sleep(panel, sleep);
}

static bool safe_key(void)
{
    return muse_gpio_safe_key(SW2_SETUP, true);
}

static unsigned poll_buttons(void)
{
    return muse_gpio_button_poll(&talk_button) | (muse_gpio_button_poll(&setup_button) << 2);
}

static esp_err_t power_off(void)
{
    return ESP_ERR_NOT_SUPPORTED;
}

static const muse_board_t board = {
    .name = "GOOUUU ESP32-S3-CAM V1.5",
    .width = LCD_WIDTH, .height = LCD_HEIGHT,
    .talk_button = "SW3", .aux_button = "SW2",
    .talk_hint = { LV_ALIGN_BOTTOM_RIGHT, -8, -4 },
    .aux_hint = { LV_ALIGN_BOTTOM_LEFT, 8, -4 },
#if MUSE_GOOUUU_HOLO
    .avatar_px = 192,
#endif
    .frame_ms = 40,
    .init = init,
    .display_start = display_start,
    .display_lock = display_lock,
    .display_unlock = esp_lv_adapter_unlock,
    .set_brightness = goouuu_backlight_set,
    .safe_display_off = safe_display_off,
    .panel_sleep = panel_sleep,
    .audio_init = goouuu_audio_init,
    .mic_slot = 0,
    .set_mic_gain = goouuu_audio_set_mic_gain,
    .poll_buttons = poll_buttons,
    .safe_key = safe_key,
    .power_off = power_off,
};

const muse_board_t *muse_board_get(void)
{
    return &board;
}

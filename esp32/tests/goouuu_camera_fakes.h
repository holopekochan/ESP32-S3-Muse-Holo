// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef int esp_err_t;
typedef void *esp_codec_dev_handle_t;
enum { ESP_OK, ESP_ERR_NO_MEM, ESP_ERR_INVALID_SIZE, ESP_ERR_INVALID_RESPONSE,
       ESP_ERR_INVALID_STATE, ESP_ERR_NOT_SUPPORTED, ESP_ERR_TIMEOUT, ESP_FAIL = -1 };
enum { MALLOC_CAP_8BIT = 1, MALLOC_CAP_SPIRAM = 2, MALLOC_CAP_DMA = 4, MALLOC_CAP_INTERNAL = 8 };
typedef enum { FRAMESIZE_VGA, FRAMESIZE_QVGA } framesize_t;
enum { PIXFORMAT_JPEG = 4, CAMERA_FB_IN_PSRAM = 1, CAMERA_GRAB_WHEN_EMPTY = 1 };
typedef struct {
    int pin_pwdn, pin_reset, pin_xclk, pin_sccb_sda, pin_sccb_scl;
    int pin_d0, pin_d1, pin_d2, pin_d3, pin_d4, pin_d5, pin_d6, pin_d7;
    int pin_vsync, pin_href, pin_pclk, xclk_freq_hz, pixel_format;
    framesize_t frame_size;
    int jpeg_quality, fb_count, fb_location, grab_mode;
    size_t jpeg_buffer_size;
} camera_config_t;
typedef struct { uint8_t *buf; size_t len; int width, height, format; } camera_fb_t;
enum { OV3660_PID = 0x3660 };
typedef struct sensor {
    struct { int PID; } id;
    int (*set_reg)(struct sensor *, int, int, int);
    int (*set_vflip)(struct sensor *, int);
    int (*set_hmirror)(struct sensor *, int);
} sensor_t;
sensor_t *esp_camera_sensor_get(void);
esp_err_t esp_camera_init(const camera_config_t *);
camera_fb_t *esp_camera_fb_get(void);
void esp_camera_fb_return(camera_fb_t *);
esp_err_t esp_camera_deinit(void);
void *heap_caps_malloc(size_t, uint32_t);
size_t heap_caps_get_free_size(uint32_t);
size_t heap_caps_get_largest_free_block(uint32_t);
int mbedtls_base64_encode(unsigned char *, size_t, size_t *, const unsigned char *, size_t);
const char *esp_err_to_name(esp_err_t);
void fake_camera_log(const char *, const char *, ...);
#define ESP_LOGI fake_camera_log
#define ESP_LOGW fake_camera_log
#define CONFIG_MUSE_GOOUUU_CAMERA 1

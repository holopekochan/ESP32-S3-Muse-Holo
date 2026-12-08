// SPDX-License-Identifier: Apache-2.0
#include "goouuu_camera.h"
#include "goouuu_audio.h"
#include "camera.h"

#include <stdlib.h>
#include <string.h>
#include "esp_camera.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "mbedtls/base64.h"

/* The upstream camera.capture transport budget. The OV3660 supplies JPEG directly. */
#define JPEG_MAX_BYTES (150 * 1024)
#define QVGA_MAX_BYTES (64 * 1024)
static const char *TAG = "goouuu_cam";
static bool camera_fault;

/* OV3660 SYSTEM_CTRL0[6] suspends the sensor through SCCB. The carrier
 * has no PWDN GPIO. The next esp_camera_init restores XCLK and its OV3660
 * reset sequence explicitly clears standby before frames restart. */
static void standby_ov3660(void)
{
    enum { SYSTEM_CTRL0 = 0x3008, SOFTWARE_POWER_DOWN = 1 << 6 };
    sensor_t *sensor = esp_camera_sensor_get();
    if (sensor && sensor->id.PID == OV3660_PID && sensor->set_reg &&
        sensor->set_reg(sensor, SYSTEM_CTRL0, SOFTWARE_POWER_DOWN, SOFTWARE_POWER_DOWN) != 0) {
        ESP_LOGW(TAG, "OV3660 standby write failed, continuing camera shutdown");
    }
}

static esp_err_t take_photo(framesize_t size, camera_frame_t *out)
{
    const size_t cap = size == FRAMESIZE_VGA ? JPEG_MAX_BYTES : QVGA_MAX_BYTES;
    /* GOOUUU ESP32-S3-CAM V1.5. Single PSRAM framebuffer, no shared I2S
     * port: the S3's LCD_CAM peripheral clocks the OV3660 and receives DVP. */
    const camera_config_t config = {
        .pin_pwdn = -1, .pin_reset = -1,
        .pin_xclk = 15, .pin_sccb_sda = 4, .pin_sccb_scl = 5,
        .pin_d0 = 11, .pin_d1 = 9, .pin_d2 = 8, .pin_d3 = 10,
        .pin_d4 = 12, .pin_d5 = 18, .pin_d6 = 17, .pin_d7 = 16,
        .pin_vsync = 6, .pin_href = 7, .pin_pclk = 13,
        .xclk_freq_hz = 20000000, .pixel_format = PIXFORMAT_JPEG,
        .frame_size = size, .jpeg_quality = 12, .fb_count = 1,
        .fb_location = CAMERA_FB_IN_PSRAM, .grab_mode = CAMERA_GRAB_WHEN_EMPTY,
        .jpeg_buffer_size = cap,
    };
    const uint32_t dma_caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA;
    ESP_LOGI(TAG, "starting %s, internal DMA free %u, largest %u",
             size == FRAMESIZE_VGA ? "VGA" : "QVGA",
             (unsigned)heap_caps_get_free_size(dma_caps),
             (unsigned)heap_caps_get_largest_free_block(dma_caps));
    esp_err_t err = esp_camera_init(&config);
    if (err != ESP_OK) return err;
    sensor_t *sensor = esp_camera_sensor_get();
    if (sensor && sensor->set_vflip && sensor->set_hmirror) {
        sensor->set_vflip(sensor, 1);
        sensor->set_hmirror(sensor, 1);
    }

    /* A cold sensor needs several frames for exposure and white balance.
     * esp_camera_fb_get has its own four-second timeout: stop on the first
     * timeout, leaving time for the smaller retry within the command deadline. */
    for (int i = 0; i < 3; ++i) {
        camera_fb_t *fb = esp_camera_fb_get();
        /* Stop producing pixels while the final JPEG is still owned. No
         * other frame is needed, even when this acquisition timed out. */
        if (i == 2 || !fb) standby_ov3660();
        if (!fb) {
            err = ESP_ERR_TIMEOUT;
            break;
        }
        if (i == 2) {
            if (fb->len > cap) {
                err = ESP_ERR_INVALID_SIZE;
            } else if (fb->format != PIXFORMAT_JPEG || !fb->buf || fb->len < 4 ||
                       fb->buf[0] != 0xff || fb->buf[1] != 0xd8 ||
                       fb->buf[fb->len - 2] != 0xff || fb->buf[fb->len - 1] != 0xd9) {
                err = ESP_ERR_INVALID_RESPONSE;
            } else {
                uint8_t *jpeg = heap_caps_malloc(fb->len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
                if (!jpeg) {
                    err = ESP_ERR_NO_MEM;
                } else {
                    memcpy(jpeg, fb->buf, fb->len);
                    *out = (camera_frame_t){.jpeg = jpeg, .len = fb->len,
                        .width = fb->width, .height = fb->height, .priv = jpeg};
                }
            }
        }
        esp_camera_fb_return(fb);
    }
    /* This board has no PWDN wire. Deinit tears down DMA/SCCB and stops
     * the sensor clock before the JPEG is encoded, uploaded or retained. */
    esp_err_t stop = esp_camera_deinit();
    if (stop != ESP_OK) {
        free(out->priv);
        *out = (camera_frame_t){0};
        camera_fault = true;
        return stop;
    }
    return err;
}

static esp_err_t capture(camera_frame_t *out)
{
    if (camera_fault) return ESP_ERR_INVALID_STATE;
    /* Keep one hold across both sizes. camera_capture() owns the backend lock
     * until the returned JPEG is released, including on the native still path. */
    esp_err_t err = goouuu_speaker_quiet_begin();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "speaker quiet failed: %s", esp_err_to_name(err));
        return err;
    }
    err = take_photo(FRAMESIZE_VGA, out);
    /* esp32-camera 2.2.0 reports ESP_FAIL for framebuffer, DMA descriptor
     * and queue allocation failures. QVGA uses fewer of all three in PSRAM DMA mode. */
    if (!camera_fault && (err == ESP_FAIL || err == ESP_ERR_NO_MEM || err == ESP_ERR_INVALID_SIZE ||
                          err == ESP_ERR_TIMEOUT || err == ESP_ERR_INVALID_RESPONSE)) {
        ESP_LOGW(TAG, "VGA capture failed: %s; trying QVGA", esp_err_to_name(err));
        err = take_photo(FRAMESIZE_QVGA, out);
    }
    goouuu_speaker_quiet_end();
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "JPEG %dx%d, %u bytes, camera stopped", out->width, out->height, (unsigned)out->len);
    } else {
        ESP_LOGW(TAG, "capture failed: %s", esp_err_to_name(err));
    }
    return err;
}

static void release(camera_frame_t *frame)
{
    free(frame->priv);
}

static const camera_driver_t driver = {
    .name = "GOOUUU OV3660", .max_width = 640, .max_height = 480,
    .capture = capture, .release = release,
};

void goouuu_camera_register(void)
{
    camera_register(&driver);  /* Registration alone never starts the sensor. */
}

bool goouuu_camera_capture_b64(char **jpeg_base64, const char **error)
{
    *jpeg_base64 = NULL;
    *error = NULL;
    camera_frame_t frame;
    esp_err_t err = camera_capture(&frame);
    if (err != ESP_OK) {
        *error = err == ESP_ERR_INVALID_STATE ? "camera unavailable or already capturing"
               : err == ESP_ERR_TIMEOUT ? "camera sent no frame"
               : err == ESP_ERR_NO_MEM ? "insufficient camera memory"
               : "OV3660 capture failed";
        return false;
    }
    size_t cap = ((frame.len + 2) / 3) * 4 + 1, written = 0;
    char *encoded = heap_caps_malloc(cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!encoded) {
        *error = "insufficient camera encoding memory";
    } else if (mbedtls_base64_encode((unsigned char *)encoded, cap, &written,
                                     frame.jpeg, frame.len) == 0) {
        encoded[written] = 0;
        *jpeg_base64 = encoded;
    } else {
        free(encoded);
        *error = "camera JPEG encoding failed";
    }
    camera_release(&frame);
    return *jpeg_base64 != NULL;
}

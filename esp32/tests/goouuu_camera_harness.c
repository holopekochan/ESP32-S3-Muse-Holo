// SPDX-License-Identifier: Apache-2.0
#include "goouuu_camera_fakes.h"
#include "goouuu_camera.h"
#include "camera.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>

enum failure { OK, QUIET_BUSY, VGA_DMA_OOM, FRAME_TIMEOUT, BAD_EOI,
               COPY_OOM, ENCODE_OOM, STANDBY_WRITE_ERROR, OTHER_SENSOR, STOP_ERROR };
static enum failure fault;
static bool quiet, running, lent, standby, standby_attempted;
static unsigned attempts, holds, releases, returned;
static size_t cap, encoded_size;
static uint8_t pixels[150 * 1024];
static camera_fb_t fb;

esp_err_t goouuu_speaker_quiet_begin(void)
{
    assert(!quiet && !running);
    if (fault == QUIET_BUSY) return ESP_ERR_INVALID_STATE;
    quiet = true;
    ++holds;
    return ESP_OK;
}
void goouuu_speaker_quiet_end(void)
{
    assert(quiet && !running && !lent);
    quiet = false;
    ++releases;
}
static int set_sensor_reg(sensor_t *s, int reg, int mask, int value)
{
    assert(s->id.PID == OV3660_PID && reg == 0x3008 && mask == 0x40 && value == 0x40);
    assert(running && quiet && !standby_attempted && (lent || fault == FRAME_TIMEOUT));
    standby_attempted = true;
    if (fault == STANDBY_WRITE_ERROR) return -1;
    standby = true;
    return 0;
}

sensor_t *esp_camera_sensor_get(void)
{
    assert(running);
    static sensor_t sensor = { .set_reg = set_sensor_reg };
    sensor.id.PID = fault == OTHER_SENSOR ? 0x2640 : OV3660_PID;
    return &sensor;
}

esp_err_t esp_camera_init(const camera_config_t *cfg)
{
    assert(quiet && !running && !lent);
    assert(cfg->fb_count == 1 && cfg->fb_location == CAMERA_FB_IN_PSRAM);
    /* A still already in progress must exclude a competing capture. */
    camera_frame_t other;
    assert(camera_capture(&other) == ESP_ERR_INVALID_STATE);
    ++attempts;
    bool vga = cfg->frame_size == FRAMESIZE_VGA;
    assert(vga == (attempts == 1));
    if (vga && fault == VGA_DMA_OOM) return ESP_FAIL;
    running = true;
    standby = standby_attempted = false;  /* software reset / defaults */
    cap = cfg->jpeg_buffer_size;
    assert(cap == (vga ? sizeof(pixels) : 64 * 1024));
    memset(pixels, 0x31, cap);
    pixels[0] = pixels[cap-2] = 0xff;
    pixels[1] = 0xd8;
    pixels[cap-1] = fault == BAD_EOI ? 0 : 0xd9;
    fb = (camera_fb_t){pixels, cap, vga ? 640 : 320, vga ? 480 : 240, PIXFORMAT_JPEG};
    return ESP_OK;
}
camera_fb_t *esp_camera_fb_get(void)
{
    assert(quiet && running && !lent && !standby_attempted);
    if (fault == FRAME_TIMEOUT) return NULL;
    lent = true;
    return &fb;
}
void esp_camera_fb_return(camera_fb_t *frame)
{
    assert(quiet && running && lent && frame == &fb);
    lent = false;
    ++returned;
}
esp_err_t esp_camera_deinit(void)
{
    assert(quiet && running && !lent);
    assert(standby_attempted == (fault != OTHER_SENSOR));
    assert(standby == (fault != OTHER_SENSOR && fault != STANDBY_WRITE_ERROR));
    running = false;
    return fault == STOP_ERROR ? ESP_FAIL : ESP_OK;
}
void *heap_caps_malloc(size_t n, uint32_t caps)
{
    assert(caps == (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (running) {
        assert(quiet && lent && n == fb.len && (standby_attempted || fault == OTHER_SENSOR));
        if (fault == COPY_OOM) return NULL;
    } else {
        assert(!quiet && !lent);
        encoded_size = n;
        if (fault == ENCODE_OOM) return NULL;
    }
    return malloc(n);
}
size_t heap_caps_get_free_size(uint32_t c) { assert(c == (MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA)); return 32768; }
size_t heap_caps_get_largest_free_block(uint32_t c) { return heap_caps_get_free_size(c) / 2; }
const char *esp_err_to_name(esp_err_t e) { (void)e; return ""; }
void fake_camera_log(const char *tag, const char *fmt, ...) { (void)tag; (void)fmt; }
int mbedtls_base64_encode(unsigned char *out, size_t size, size_t *written,
                          const unsigned char *in, size_t n)
{
    assert(!quiet && !running && !lent && n == fb.len && memcmp(in,pixels,n) == 0);
    *written = (n + 2) / 3 * 4;
    assert(size == *written + 1);
    memset(out, 'x', *written);
    return 0;
}
static void run(enum failure f, bool success, unsigned tries, unsigned frames)
{
    fault = f;
    attempts = holds = releases = returned = 0;
    encoded_size = 0;
    char *encoded = NULL;
    const char *err = NULL;
    assert(goouuu_camera_capture_b64(&encoded, &err) == success);
    assert(releases == holds && !quiet && !lent && !running);
    assert(attempts == tries && returned == frames);
    assert(holds == (f == QUIET_BUSY ? 0u : 1u));
    assert((encoded != NULL) == success && (err == NULL) == success);
    if (success) {
        assert(encoded_size == (tries == 1 ? 204801u : 87385u));
        assert(strlen(encoded) == encoded_size - 1);
        free(encoded);
    }
}
int main(void)
{
    goouuu_camera_register();
    run(OK, true, 1, 3);
    run(QUIET_BUSY, false, 0, 0);
    run(VGA_DMA_OOM, true, 2, 3);
    run(FRAME_TIMEOUT, false, 2, 0);
    run(BAD_EOI, false, 2, 6);
    run(COPY_OOM, false, 2, 6);
    run(ENCODE_OOM, false, 1, 3);
    run(STANDBY_WRITE_ERROR, true, 1, 3);
    run(OTHER_SENSOR, true, 1, 3);
    run(OK, true, 1, 3);
    run(STOP_ERROR, false, 1, 3);
    char *encoded;
    const char *err;
    assert(!goouuu_camera_capture_b64(&encoded,&err) && encoded == NULL && err);
    assert(attempts == 1 && holds == 1); /* failed teardown blocks another init */
    return 0;
}

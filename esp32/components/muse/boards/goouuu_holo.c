// SPDX-License-Identifier: Apache-2.0
#include "goouuu_holo.h"
#include "muse_pixel.h"

#include <string.h>

/* Source art is already antialiased at the panel's 192x192 display size.
 * Each opaque, continuous-tone image is stored directly as RGB565. */
enum { EDGE = 192, AREA = EDGE * EDGE, FRAME_BYTES = AREA * 2 };
extern const uint8_t atlas[] __asm__("_binary_goouuu_holo_atlas_start");
enum face { IDLE, LISTENING, THINKING, WORKING, SPEAKING, SPEAKING_OPEN, HAPPY, ERROR_FACE, SLEEPING };
typedef struct {
    enum face face;
    int x, y;
} illustration_t;

static illustration_t current;
static bool changed = true;
static uint16_t background;
static int canvas_size;
static uint8_t scale_map[512];

static const uint32_t accents[MUSE_MODE_COUNT] = {
    [MUSE_MODE_BOOT] = 0xa9c0ff, [MUSE_MODE_IDLE] = 0xa77dff,
    [MUSE_MODE_LISTENING] = 0x5cb8ff, [MUSE_MODE_THINKING] = 0xe07bff,
    [MUSE_MODE_SPEAKING] = 0x6ff0bf, [MUSE_MODE_ERROR] = 0xff5c5c,
    [MUSE_MODE_OFF] = 0x7c72d0,
};

uint32_t muse_pixel_accent(muse_mode_t mode)
{
    return accents[(unsigned)mode < MUSE_MODE_COUNT ? mode : MUSE_MODE_IDLE];
}

uint32_t muse_pixel_working_accent(void) { return 0xffb54d; }

void muse_pixel_set_background(uint32_t rgb)
{
    uint16_t next = (uint16_t)(((rgb >> 8) & 0xf800) | ((rgb >> 5) & 0x07e0) | ((rgb >> 3) & 0x001f));
    if (next != background) changed = true;
    background = next;
}

void muse_pixel_render(const muse_pose_t *pose)
{
    unsigned tick = (unsigned)(pose->mode_t * 8.0f);
    illustration_t next = {.face = IDLE};
    switch (pose->mode) {
    case MUSE_MODE_BOOT:
        next.y = tick < 6 ? 6 - (int)tick : 0;
        break;
    case MUSE_MODE_LISTENING:
        next.face = LISTENING;
        next.y = pose->level > 0.25f ? -1 : 0;
        break;
    case MUSE_MODE_THINKING:
        next.face = pose->working ? WORKING : THINKING;
        if (pose->working) next.y = tick % 8 < 3 ? -1 : 0;
        else next.x = tick % 24 < 6 ? 1 : 0;
        break;
    case MUSE_MODE_SPEAKING:
        next.face = pose->level > 0.10f && tick % 4 != 0 ? SPEAKING_OPEN : SPEAKING;
        break;
    case MUSE_MODE_ERROR:
        next.face = ERROR_FACE;
        if (tick < 4) next.x = (tick & 1) ? 1 : -1;
        break;
    case MUSE_MODE_OFF:
        next.face = SLEEPING;
        next.y = tick < 6 ? (int)tick / 2 : 3;
        break;
    case MUSE_MODE_IDLE:
    default:
        if (pose->happy > 0.05f) {
            next.face = HAPPY;
            next.y = tick % 4 < 2 ? -2 : 0;
        } else {
            next.face = tick % 32 == 28 ? SLEEPING : IDLE;
            next.y = tick % 20 >= 14 ? -1 : 0;
        }
        break;
    }
    if (next.face != current.face || next.x != current.x || next.y != current.y) changed = true;
    current = next;
}

bool goouuu_holo_take_dirty(void)
{
    bool dirty = changed;
    changed = false;
    return dirty;
}

void muse_pixel_set_size(int px)
{
    if (px > (int)sizeof(scale_map)) px = sizeof(scale_map);
    if (canvas_size != px) changed = true;
    canvas_size = px;
    for (int i = 0; i < px; ++i) scale_map[i] = (uint8_t)(i * EDGE / px);
}

static const uint8_t *colors(void)
{
    return atlas + (unsigned)current.face * FRAME_BYTES;
}

static uint16_t sample(int x, int y)
{
    if ((unsigned)x >= EDGE || (unsigned)y >= EDGE) return background;
    /* IDF does not promise halfword alignment for embedded byte assets. */
    const uint8_t *p = colors() + 2 * (y * EDGE + x);
    return (uint16_t)(p[0] | (uint16_t)p[1] << 8);
}

void muse_pixel_scale(uint16_t *dst, int stride, int x0, int x1, int y0, int y1)
{
    int count = x1 - x0 + 1;
    for (int y = y0; y <= y1; ++y, dst += stride) {
        int sy = scale_map[y] - current.y;
        /* The board uses the native size: one flash-to-strip copy per scanline. */
        if (canvas_size == EDGE && !background) {
            if ((unsigned)sy >= EDGE) {
                memset(dst, 0, (size_t)count * sizeof(*dst));
                continue;
            }
            int start = x0 > current.x ? x0 : current.x;
            int end = x1 < current.x + EDGE-1 ? x1 : current.x + EDGE-1;
            if (start > end) {
                memset(dst, 0, (size_t)count * sizeof(*dst));
                continue;
            }
            memset(dst, 0, (size_t)(start-x0) * sizeof(*dst));
            memcpy(dst + start-x0, colors() + 2 * (sy*EDGE + start-current.x),
                   (size_t)(end-start+1) * sizeof(*dst));
            memset(dst + end-x0+1, 0, (size_t)(x1-end) * sizeof(*dst));
        } else {
            for (int x = x0; x <= x1; ++x) dst[x-x0] = sample(scale_map[x] - current.x, sy);
        }
    }
}

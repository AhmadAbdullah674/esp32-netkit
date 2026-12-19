/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/* frame_src_synth: a test pattern made on this device, at a steady rate.
 * Eight colour bars that never change, and a white square that moves, so
 * that most of the picture stays the same from one frame to the next. */

#include <stdlib.h>

#include "frame_src.h"
#include "osal.h"

#define SQUARE  24      /* pixels */

typedef struct {
    frame_src_t base;
    frame_info_t info;
    uint32_t frame;         /* number of the frame being read */
    int line;               /* next line to hand out */
    uint64_t due_ms;        /* when the next frame is due */
} synth_t;

/* The classic bars, left to right: white, yellow, cyan, green, magenta, red, blue, black. */
static const uint8_t bars[8][3] = {     /* Y, U, V */
    { 180, 128, 128 }, { 162, 44, 142 }, { 131, 156, 44 }, { 112, 72, 58 },
    { 84, 184, 198 },  { 65, 100, 212 }, { 35, 212, 114 }, { 16, 128, 128 },
};

static bool synth_open(frame_src_t *src, frame_info_t *info)
{
    synth_t *s = (synth_t *)src;
    *info = s->info;
    s->frame = 0;
    s->due_ms = osal_time_ms();
    return true;
}

static bool synth_begin(frame_src_t *src, uint32_t *time_ms)
{
    synth_t *s = (synth_t *)src;
    uint64_t now = osal_time_ms();
    if (now < s->due_ms) {
        osal_sleep_ms((uint32_t)(s->due_ms - now));
        now = s->due_ms;
    }
    /* A reader that is too slow gets fewer frames, not a growing queue. */
    s->due_ms = now + 1000u / s->info.fps;
    s->frame++;
    s->line = 0;
    *time_ms = (uint32_t)now;
    return true;
}

static bool synth_read(frame_src_t *src, uint8_t *buf, int lines)
{
    synth_t *s = (synth_t *)src;
    int width = s->info.width, height = s->info.height;
    int box_x = (int)((s->frame * 4u) % (unsigned)(width - SQUARE));
    int box_y = (height - SQUARE) / 2;

    if (s->line + lines > height) {
        frame_src_set_error("more lines asked for than the frame has");
        return false;
    }
    for (int i = 0; i < lines; i++, s->line++) {
        bool box_line = s->line >= box_y && s->line < box_y + SQUARE;
        for (int x = 0; x < width; x += 2) {
            const uint8_t *c = bars[x * 8 / width];
            bool in_box = box_line && x >= box_x && x < box_x + SQUARE;
            *buf++ = in_box ? 235 : c[0];
            *buf++ = in_box ? 128 : c[1];
            *buf++ = in_box ? 235 : c[0];
            *buf++ = in_box ? 128 : c[2];
        }
    }
    return true;
}

static void synth_end(frame_src_t *src)
{
    (void)src;
}

static void synth_close(frame_src_t *src)
{
    free(src);
}

frame_src_t *frame_src_synth(int width, int height, int fps)
{
    if (width < 2 * SQUARE || height < SQUARE || (width & 1) != 0 || fps < 1 || fps > 60 ||
        width > 4080 || height > 4080) {
        frame_src_set_error("test pattern: bad size or rate");
        return NULL;
    }
    synth_t *s = calloc(1, sizeof(*s));
    if (s == NULL) {
        frame_src_set_error("out of memory");
        return NULL;
    }
    s->base.name = "test pattern";
    s->base.open = synth_open;
    s->base.begin = synth_begin;
    s->base.read = synth_read;
    s->base.end = synth_end;
    s->base.close = synth_close;
    s->info.width = (uint16_t)width;
    s->info.height = (uint16_t)height;
    s->info.fps = (uint8_t)fps;
    return &s->base;
}

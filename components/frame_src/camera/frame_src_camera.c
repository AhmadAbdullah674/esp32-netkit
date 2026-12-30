/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/* frame_src_camera: pictures from an Arducam Mini 2MP Plus.
 *
 * The camera board stores each picture in its own memory. begin() tells
 * it to take one and waits until it is complete; read() then fetches the
 * lines that are asked for over SPI. No picture is held on this device,
 * and nothing is lost when the reader is slow: the picture waits in the
 * camera until the next begin(). */

#include <stdio.h>
#include <stdlib.h>

#include "arducam.h"
#include "frame_src.h"
#include "osal.h"

/* How long a picture may take to arrive. The sensor sends more than 10 a
 * second at every size. */
#define CAPTURE_TIMEOUT_MS  1000

typedef struct {
    frame_src_t base;
    arducam_t *cam;
    frame_info_t info;
    int line;               /* next line to hand out */
    uint64_t due_ms;        /* when the next frame is due */
} camera_t;

static bool camera_open(frame_src_t *src, frame_info_t *info)
{
    camera_t *c = (camera_t *)src;
    if (!arducam_set_mode(c->cam, ARDUCAM_FORMAT_YUYV, c->info.width, c->info.height)) {
        frame_src_set_error(arducam_last_error());
        return false;
    }
    *info = c->info;
    c->due_ms = osal_time_ms();
    return true;
}

static bool camera_begin(frame_src_t *src, uint32_t *time_ms)
{
    camera_t *c = (camera_t *)src;
    uint32_t want = (uint32_t)c->info.width * c->info.height * 2, bytes = 0;
    uint64_t now = osal_time_ms();
    if (now < c->due_ms) {
        osal_sleep_ms((uint32_t)(c->due_ms - now));
        now = c->due_ms;
    }
    /* A reader that is too slow gets fewer frames, not a growing queue. */
    c->due_ms = now + 1000u / c->info.fps;
    c->line = c->info.height;       /* nothing to read if the capture fails */

    if (!arducam_capture(c->cam, CAPTURE_TIMEOUT_MS, &bytes)) {
        frame_src_set_error(arducam_last_error());
        return false;
    }
    if (bytes != want) {
        char text[80];
        snprintf(text, sizeof(text), "the camera sent %u bytes, %u expected", (unsigned)bytes, (unsigned)want);
        frame_src_set_error(text);
        return false;
    }
    c->line = 0;
    *time_ms = (uint32_t)osal_time_ms();
    return true;
}

static bool camera_read(frame_src_t *src, uint8_t *buf, int lines)
{
    camera_t *c = (camera_t *)src;
    if (lines < 0 || c->line + lines > c->info.height) {
        frame_src_set_error("more lines asked for than the frame has");
        return false;
    }
    if (!arducam_fifo_read(c->cam, buf, (size_t)lines * c->info.width * 2)) {
        frame_src_set_error(arducam_last_error());
        return false;
    }
    c->line += lines;
    return true;
}

static void camera_end(frame_src_t *src)
{
    (void)src;      /* the next capture clears what was not read */
}

static void camera_close(frame_src_t *src)
{
    free(src);      /* the camera stays the caller's */
}

frame_src_t *frame_src_camera(struct arducam *cam, int width, int height, int fps)
{
    if (cam == NULL) {
        frame_src_set_error("camera: no camera given");
        return NULL;
    }
    if (width < 64 || width > 640 || width % 16 != 0 || width * 3 != height * 4 || fps < 1 || fps > 30) {
        frame_src_set_error("camera: the size must be 4:3 with a width divisible by 16 up to 640, the rate 1 to 30");
        return NULL;
    }
    camera_t *c = calloc(1, sizeof(*c));
    if (c == NULL) {
        frame_src_set_error("out of memory");
        return NULL;
    }
    c->base.name = "camera";
    c->base.open = camera_open;
    c->base.begin = camera_begin;
    c->base.read = camera_read;
    c->base.end = camera_end;
    c->base.close = camera_close;
    c->cam = cam;
    c->info.width = (uint16_t)width;
    c->info.height = (uint16_t)height;
    c->info.fps = (uint8_t)fps;
    return &c->base;
}

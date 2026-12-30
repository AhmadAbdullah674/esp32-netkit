/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/*
 * frame_src - where video frames come from.
 *
 * The video pipeline asks a frame source for one picture after another,
 * a few lines at a time, and does not care what stands behind it:
 *
 *     frame_src_synth()    a moving test pattern made on this device
 *     frame_src_http()     frames fetched from a computer on the network
 *                          (tools/frame_server.py, which runs ffmpeg)
 *     frame_src_camera()   an Arducam Mini 2MP Plus camera (arducam.h)
 *
 * Using one:
 *
 *     frame_info_t info;
 *     if (src != NULL && src->open(src, &info)) {
 *         uint32_t when;
 *         while (src->begin(src, &when)) {                 // waits for the next frame
 *             for (int y = 0; y < info.height; y += 16) {
 *                 src->read(src, lines, 16);               // top to bottom
 *             }
 *             src->end(src);
 *         }
 *     }
 *
 * Frames are handed over in pieces because a whole frame does not fit in
 * this device's memory at the larger sizes (320 x 240 is 154 KB).
 *
 * Pixel format: YUYV (also called YUY2 or YUV 4:2:2), the format the
 * OV2640 camera delivers. Each pair of pixels takes 4 bytes: Y0 U Y1 V.
 * A line is width * 2 bytes.
 *
 * A source is used by one task.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint16_t width, height;     /* pixels */
    uint8_t fps;                /* frames per second the source aims for */
} frame_info_t;

typedef struct frame_src frame_src_t;

struct frame_src {
    const char *name;           /* for messages: "test pattern", "http", "camera" */

    /* Get ready and tell what the frames look like. */
    bool (*open)(frame_src_t *src, frame_info_t *info);

    /* Wait for the next frame. *time_ms: when it was taken, on this
     * device's clock (osal_time_ms). False if none came. */
    bool (*begin)(frame_src_t *src, uint32_t *time_ms);

    /* The next `lines` lines of the frame, top to bottom, into buf
     * (lines * width * 2 bytes). False on failure; the frame is then lost. */
    bool (*read)(frame_src_t *src, uint8_t *buf, int lines);

    /* Done with this frame, whether or not all of it was read. */
    void (*end)(frame_src_t *src);

    /* Give everything back, including src itself. */
    void (*close)(frame_src_t *src);
};

/* Why the last call returned false or NULL, in plain words. */
const char *frame_src_last_error(void);

/* For the sources themselves. */
void frame_src_set_error(const char *text);

/* Colour bars with a white square that moves 4 pixels every frame. */
frame_src_t *frame_src_synth(int width, int height, int fps);

/* Frames from tools/frame_server.py. url: "http://192.168.1.20:8090". */
frame_src_t *frame_src_http(const char *url);

/*
 * Pictures from an Arducam Mini 2MP Plus. cam: a camera the caller has
 * opened with arducam_open() (arducam.h); it stays the caller's, and
 * nothing else may use it while the source is open. The size must have
 * the shape 4:3 with a width divisible by 16 and at most 640: 160 x 120,
 * 320 x 240 or 640 x 480. fps, 1 to 30, is the most frames a second that
 * are taken; a large picture gives fewer, because the camera sends it
 * more slowly and reading it takes its time.
 * Returns NULL if the size or the rate is not allowed.
 */
struct arducam;
frame_src_t *frame_src_camera(struct arducam *cam, int width, int height, int fps);

#ifdef __cplusplus
}
#endif

/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/*
 * cam_http - the camera's pictures over HTTP, as the camera delivers them.
 *
 * This device only carries the bytes from the camera's memory to the
 * viewer, so a picture can be far larger than this device's memory. Two
 * formats (arducam.h):
 *
 *   JPEG, which the sensor compresses itself:
 *     /stream.mjpeg    one JPEG after another, for as long as the viewer
 *                      stays ("multipart/x-mixed-replace"). Browsers show
 *                      it in an <img>; ffplay and VLC play it.
 *     /snapshot.jpg    one picture
 *
 *   YUYV, not compressed: 2 bytes for each pixel, Y0 U Y1 V for each pair
 *   of pixels, top line first, width * height * 2 bytes a picture:
 *     /stream.yuv      one picture after another with nothing between
 *                      them. Play it with
 *                      ffplay -f rawvideo -pixel_format yuyv422 -video_size 160x120 URL
 *     /frame.yuv       one picture
 *
 * The same two handlers serve both; the format decides what they send.
 * The camera takes one picture at a time, so several viewers share the
 * pictures: with two, each gets half the rate.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "arducam.h"
#include "net_http_server.h"

typedef struct {
    uint32_t pictures;      /* sent whole */
    uint32_t bytes;         /* of those pictures */
    uint32_t last_bytes;    /* size of the last one */
    uint32_t failures;      /* pictures the camera did not deliver */
    int viewers;            /* of the stream, now */
} cam_http_stats_t;

/*
 * Set the camera up for pictures of this format and size. fps: the most
 * pictures a second each viewer of the stream gets. Call it once, before
 * the server starts. False if the camera refuses (arducam_last_error())
 * or memory is short.
 */
bool cam_http_start(arducam_t *cam, arducam_format_t format, int width, int height, int fps);

/* One picture after another, until the viewer leaves. */
void cam_http_stream_handler(http_req_t *req, void *arg);

/* One picture. */
void cam_http_picture_handler(http_req_t *req, void *arg);

void cam_http_get_stats(cam_http_stats_t *stats);

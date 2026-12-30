/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/*
 * mjpeg - the camera's own JPEG pictures over HTTP.
 *
 * The OV2640 can compress a picture to JPEG itself. This device then only
 * carries the bytes from the camera to the viewer, so pictures can be far
 * larger than its memory. Two handlers for net_http_server:
 *
 *     /stream.mjpeg    one JPEG after another, for as long as the viewer
 *                      stays ("multipart/x-mixed-replace"). Browsers show
 *                      it in an <img>; ffplay and VLC play it.
 *     /snapshot.jpg    one picture
 *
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
} mjpeg_stats_t;

/*
 * Set the camera up for JPEG pictures of this size. fps: the most
 * pictures a second each viewer of the stream gets. Call it once, before
 * the server starts. False if the camera refuses (arducam_last_error())
 * or memory is short.
 */
bool mjpeg_start(arducam_t *cam, int width, int height, int fps);

void mjpeg_stream_handler(http_req_t *req, void *arg);
void mjpeg_snapshot_handler(http_req_t *req, void *arg);

void mjpeg_get_stats(mjpeg_stats_t *stats);

/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/*
 * cam_http - the camera's pictures over HTTP, as the camera delivers them.
 *
 * This device only carries the bytes from the camera's memory to the
 * viewer, so a picture can be far larger than this device's memory. In a
 * stream, JPEGs of up to 40 KB are the exception: each is read into this
 * device's memory first, so that the sensor can make the next picture
 * while this one is sent (cam_http_ahead()). Two formats (arducam.h):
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
 *                      ffplay -f rawvideo -pixel_format yuyv422 -video_size 160x120
 *                             -vf setparams=range=full URL
 *                      (the values use the full range, 0 to 255)
 *     /frame.yuv       one picture
 *
 * The same two handlers serve both; the format decides what they send.
 * The camera takes one picture at a time, so several viewers share the
 * pictures: with two, each gets half the rate.
 *
 * For tuning the picture while it runs (tools/cam_lab.py uses these):
 *     /cam             the sensor's limits (arducam_tune_t) and what its
 *                      control arrived at, as lines of name=value.
 *                      /cam?slow=4&ae=-1&gain=8&wb=0 changes limits first;
 *                      wb is a number, 0 for automatic (arducam_awb_t).
 *                      More of them: warm, mains (0, 50, 60), expo (0 the
 *                      sensor sets the exposure, 1 the board in whole
 *                      flickers), tnr (0 or 1, the noise filter), linehz.
 *                      ahead (0 or 1) is cam_http_ahead(), not a limit of
 *                      the sensor.
 *                      /cam?measure=10 counts the sensor's pictures for 10
 *                      seconds first and adds measured_line_hz, the value
 *                      for the setting cam.linehz; no pictures meanwhile.
 *                      /cam?reset=1 sets the sensor up again first, which
 *                      undoes what was written through /reg.
 *                      /cam?calibrate=1 finds the white balance for JPEG
 *                      again (arducam_calibrate_wb()); no pictures for
 *                      the seconds it takes.
 *     /reg?b=1&r=13    one register of the sensor, in hex: b is the bank
 *                      (0 DSP, 1 sensor), r the register. &v=e5 writes
 *                      it first, &n=16 reads that many in a row. Only
 *                      after cam_http_lab(true): a wrong value can stop
 *                      the sensor until the next reset. The sensor's clock
 *                      (0x11) and the bank register (0xFF) are refused.
 * A single picture (/frame.yuv, /snapshot.jpg) also carries the gain,
 * exposure and brightness the sensor had in the header "X-Cam".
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
    /* Of the last picture sent, in milliseconds: */
    uint16_t wait_ms;       /* until the sensor had made it */
    uint16_t read_ms;       /* reading it into memory; 0 if it went the direct way */
    uint16_t send_ms;       /* sending it; the direct way reads it meanwhile */
    bool ahead;             /* it was read into memory and the next one started */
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

/* /cam: read or change the sensor's limits. */
void cam_http_tune_handler(http_req_t *req, void *arg);

/* /reg: read or write a register of the sensor, if switched on. */
void cam_http_reg_handler(http_req_t *req, void *arg);

/* Allow /reg. Off at the start. */
void cam_http_lab(bool on);

/*
 * Work one picture ahead in a stream of JPEGs, or do not. On at the
 * start. With it, a JPEG of up to 40 KB is read into memory whole and
 * the next picture is started before the first one is sent, so that the
 * sensor and the network work at the same time. It needs 40 KB of
 * memory, which cam_http_start() takes for JPEG whether this is on or
 * not; without that memory, and for larger JPEGs, single pictures and
 * YUYV, pictures go the direct way. No effect if the stream is limited
 * to fewer than 4 pictures a second: a picture started ahead would be
 * old by the time it is sent.
 */
void cam_http_ahead(bool on);

void cam_http_get_stats(cam_http_stats_t *stats);

/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/* cam_http implementation. See cam_http.h.
 *
 * Each viewer's connection has its own task (the HTTP server's). A task
 * that wants a picture takes the lock, tells the camera to take one,
 * and copies it from the camera's memory to its connection, CHUNK bytes
 * at a time. The lock is held for the whole picture, so a viewer on a
 * slow connection also slows the others. */

#include "cam_http.h"

#include <stdio.h>
#include <string.h>

#include "osal.h"

/* Bytes carried from the camera to the network in one step. */
#define CHUNK               2048

/* How long a picture may take to arrive from the sensor. */
#define CAPTURE_TIMEOUT_MS  1000

/* How long a task waits for the camera while another one sends. */
#define LOCK_TIMEOUT_MS     5000

#define BOUNDARY            "frame"

typedef enum { SENT, NO_PICTURE, VIEWER_GONE } sent_t;

static arducam_t *s_cam;
static osal_mutex_t s_lock;             /* the camera, the buffer and the counts */
static uint32_t s_buf[CHUNK / 4];       /* uint32_t: aligned for SPI */
static uint32_t s_period_ms;
static bool s_jpeg;                     /* else YUYV */
static uint32_t s_raw_bytes;            /* length of every YUYV picture */
static cam_http_stats_t s_stats;

bool cam_http_start(arducam_t *cam, arducam_format_t format, int width, int height, int fps)
{
    if (s_lock == NULL) {
        s_lock = osal_mutex_create();
    }
    if (s_lock == NULL || cam == NULL || fps < 1) {
        return false;
    }
    if (!arducam_set_mode(cam, format, width, height)) {
        return false;
    }
    s_jpeg = format == ARDUCAM_FORMAT_JPEG;
    s_raw_bytes = (uint32_t)width * (uint32_t)height * 2u;
    s_period_ms = 1000u / (uint32_t)fps;
    s_cam = cam;
    return true;
}

/* Take one picture and send it: as one part of a stream, or as a whole
 * reply. */
static sent_t send_picture(http_req_t *req, bool part)
{
    char head[112];
    uint32_t bytes = 0;
    bool ok;

    if (!osal_mutex_lock(s_lock, LOCK_TIMEOUT_MS)) {
        return NO_PICTURE;
    }
    /* A YUYV picture of another length would shift every picture after
     * it in a stream that has nothing between its pictures. */
    if (!arducam_capture(s_cam, CAPTURE_TIMEOUT_MS, &bytes) || (!s_jpeg && bytes != s_raw_bytes)) {
        s_stats.failures++;
        osal_mutex_unlock(s_lock);
        return NO_PICTURE;
    }
    if (part && !s_jpeg) {
        ok = true;                      /* the bytes and nothing else */
    } else if (part) {
        /* The line break that ends the part before is sent with the next
         * one's head, to save a packet. */
        int n = snprintf(head, sizeof(head),
                         "\r\n--" BOUNDARY "\r\nContent-Type: image/jpeg\r\nContent-Length: %u\r\n\r\n",
                         (unsigned)bytes);
        ok = http_reply_write(req, head, (size_t)n);
    } else {
        ok = http_reply_begin(req, 200, s_jpeg ? "image/jpeg" : "application/octet-stream",
                              "Cache-Control: no-store\r\n", (long)bytes);
    }
    for (uint32_t left = bytes; ok && left > 0;) {
        uint32_t n = left < CHUNK ? left : CHUNK;
        /* Read in whole words; what is read past the picture is not sent. */
        if (!arducam_fifo_read(s_cam, (uint8_t *)s_buf, (n + 3u) & ~3u)) {
            s_stats.failures++;
            osal_mutex_unlock(s_lock);
            return VIEWER_GONE;         /* the reply cannot be completed */
        }
        ok = http_reply_write(req, s_buf, n);
        left -= n;
    }
    if (ok) {
        s_stats.pictures++;
        s_stats.bytes += bytes;
        s_stats.last_bytes = bytes;
    }
    osal_mutex_unlock(s_lock);
    return ok ? SENT : VIEWER_GONE;
}

static void count_viewer(int change)
{
    osal_mutex_lock(s_lock, OSAL_WAIT_FOREVER);
    s_stats.viewers += change;
    osal_mutex_unlock(s_lock);
}

void cam_http_stream_handler(http_req_t *req, void *arg)
{
    (void)arg;
    if (s_cam == NULL) {
        http_reply_text(req, 503, "the camera is not running\n");
        return;
    }
    if (!http_reply_begin(req, 200,
                          s_jpeg ? "multipart/x-mixed-replace; boundary=" BOUNDARY : "application/octet-stream",
                          "Cache-Control: no-store\r\n", HTTP_LENGTH_UNTIL_CLOSE) ||
        strcmp(http_req_method(req), "HEAD") == 0) {
        return;
    }
    count_viewer(+1);
    while (!http_req_stopping(req)) {
        uint64_t start = osal_time_ms();
        sent_t sent = send_picture(req, true);
        if (sent == VIEWER_GONE) {
            break;
        }
        if (sent == NO_PICTURE) {
            osal_sleep_ms(500);
            continue;
        }
        uint64_t took = osal_time_ms() - start;
        if (took < s_period_ms) {
            osal_sleep_ms((uint32_t)(s_period_ms - took));
        }
    }
    count_viewer(-1);
}

void cam_http_picture_handler(http_req_t *req, void *arg)
{
    (void)arg;
    if (s_cam == NULL) {
        http_reply_text(req, 503, "the camera is not running\n");
    } else if (strcmp(http_req_method(req), "HEAD") == 0) {
        /* No picture is taken for it. */
        http_reply(req, 200, s_jpeg ? "image/jpeg" : "application/octet-stream", NULL, 0);
    } else if (send_picture(req, false) == NO_PICTURE) {
        http_reply_text(req, 503, "the camera delivered no picture\n");
    }
}

void cam_http_get_stats(cam_http_stats_t *stats)
{
    if (s_lock == NULL) {
        memset(stats, 0, sizeof(*stats));
        return;
    }
    osal_mutex_lock(s_lock, OSAL_WAIT_FOREVER);
    *stats = s_stats;
    osal_mutex_unlock(s_lock);
}

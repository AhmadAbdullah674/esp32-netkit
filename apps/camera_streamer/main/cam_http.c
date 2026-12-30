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
#include <stdlib.h>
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
static int s_width, s_height;
static cam_http_stats_t s_stats;
static bool s_lab;                      /* /reg is allowed */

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
    s_width = width;
    s_height = height;
    s_period_ms = 1000u / (uint32_t)fps;
    s_cam = cam;
    return true;
}

/* Take one picture and send it: as one part of a stream, or as a whole
 * reply. */
static sent_t send_picture(http_req_t *req, bool part)
{
    char head[160];
    uint32_t bytes = 0;
    bool ok;

    if (!osal_mutex_lock(s_lock, LOCK_TIMEOUT_MS)) {
        return NO_PICTURE;
    }
    if (!part) {
        /* What the sensor's control stood at, for whoever tunes it. */
        arducam_status_t st = { 0 };
        arducam_get_status(s_cam, &st);
        snprintf(head, sizeof(head),
                 "Cache-Control: no-store\r\nX-Cam: gain_x16=%u exposure=%u luma=%u clock_div=%u wb_r=%u wb_b=%u wb_state=%u\r\n",
                 st.gain_x16, st.exposure, st.luma, st.clock_div, st.wb_r, st.wb_b, st.wb_state);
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
        ok = http_reply_begin(req, 200, s_jpeg ? "image/jpeg" : "application/octet-stream", head, (long)bytes);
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

/* ---- Tuning while it runs ----------------------------------------------- */

void cam_http_lab(bool on)
{
    s_lab = on;
}

void cam_http_tune_handler(http_req_t *req, void *arg)
{
    static const char *const NAME[] = { "slow", "ae", "gain", "wb", "warm" };
    char value[12], text[224];
    arducam_tune_t tune;
    arducam_status_t st = { 0 };
    (void)arg;
    if (s_cam == NULL || !osal_mutex_lock(s_lock, LOCK_TIMEOUT_MS)) {
        http_reply_text(req, 503, "the camera is not running or busy\n");
        return;
    }
    /* reset=1: set the sensor up again, which undoes every register that
     * was written through /reg. */
    if (http_req_param(req, "reset", value, sizeof(value)) &&
        !arducam_set_mode(s_cam, s_jpeg ? ARDUCAM_FORMAT_JPEG : ARDUCAM_FORMAT_YUYV, s_width, s_height)) {
        snprintf(text, sizeof(text), "the sensor was not set up again: %s\n", arducam_last_error());
        osal_mutex_unlock(s_lock);
        http_reply_text(req, 502, text);
        return;
    }
    /* calibrate=1: find the white balance for JPEG again (cam_http.h). */
    if (http_req_param(req, "calibrate", value, sizeof(value)) && !arducam_calibrate_wb(s_cam, 8000)) {
        snprintf(text, sizeof(text), "%s\n", arducam_last_error());
        osal_mutex_unlock(s_lock);
        http_reply_text(req, 502, text);
        return;
    }
    arducam_get_tune(s_cam, &tune);
    int now[5] = { tune.slow, tune.ae_level, tune.gain_max, tune.awb, tune.warm };
    bool change = false, ok = true;
    for (int i = 0; i < 5; i++) {
        if (http_req_param(req, NAME[i], value, sizeof(value))) {
            char *end;
            long n = strtol(value, &end, 10);
            ok = ok && end != value && *end == '\0' && n >= -128 && n <= 255;
            now[i] = (int)n;
            change = true;
        }
    }
    if (ok && change) {
        tune = (arducam_tune_t){ (int8_t)now[1], (uint8_t)now[2], (uint8_t)now[0], (uint8_t)now[3], (uint8_t)now[4] };
        ok = now[1] >= -2 && now[1] <= 2 && arducam_set_tune(s_cam, &tune);
    }
    if (!ok) {
        snprintf(text, sizeof(text), "not changed: slow 1, 2 or 4; ae -2 to 2; gain 2 to 128; wb 0 to 5; warm 0 to 4. %s\n",
                 change ? arducam_last_error() : "");
        osal_mutex_unlock(s_lock);
        http_reply_text(req, 400, text);
        return;
    }
    bool read = arducam_get_status(s_cam, &st);
    osal_mutex_unlock(s_lock);
    snprintf(text, sizeof(text),
             "slow=%d\nae=%d\ngain=%d\nwb=%d\nwarm=%d\nsensor=%s\ngain_x16=%u\nexposure=%u\nluma=%u\nclock_div=%u\n"
             "wb_r=%u\nwb_b=%u\nwb_state=%u\n",
             tune.slow, tune.ae_level, tune.gain_max, tune.awb, tune.warm, read ? "ok" : "no answer",
             st.gain_x16, st.exposure, st.luma, st.clock_div, st.wb_r, st.wb_b, st.wb_state);
    http_reply_text(req, 200, text);
}

void cam_http_reg_handler(http_req_t *req, void *arg)
{
    char b[4], r[8], v[8], n[8], text[3 * 64 + 4];
    (void)arg;
    if (!s_lab) {
        http_reply_text(req, 403, "switched off. Switch it on with the setting cam.lab 1\n");
        return;
    }
    if (s_cam == NULL || !http_req_param(req, "b", b, sizeof(b)) || !http_req_param(req, "r", r, sizeof(r))) {
        http_reply_text(req, 400, "use /reg?b=BANK&r=REGISTER in hex, with &v=VALUE to write or &n=COUNT to read more\n");
        return;
    }
    int bank = atoi(b), count = http_req_param(req, "n", n, sizeof(n)) ? atoi(n) : 1, len = 0;
    unsigned reg = (unsigned)strtoul(r, NULL, 16);
    if (count < 1 || count > 64 || reg + (unsigned)count > 256 || !osal_mutex_lock(s_lock, LOCK_TIMEOUT_MS)) {
        http_reply_text(req, 400, "n is 1 to 64 and must stay below register 0x100, or the camera is busy\n");
        return;
    }
    bool ok = !http_req_param(req, "v", v, sizeof(v)) ||
              arducam_sensor_write(s_cam, bank, (uint8_t)reg, (uint8_t)strtoul(v, NULL, 16));
    for (int i = 0; ok && i < count; i++) {
        uint8_t value;
        ok = arducam_sensor_read(s_cam, bank, (uint8_t)(reg + (unsigned)i), &value);
        len += snprintf(text + len, sizeof(text) - (size_t)len, "%02x%c", value, i + 1 < count ? ' ' : '\n');
    }
    osal_mutex_unlock(s_lock);
    if (ok) {
        http_reply_text(req, 200, text);
    } else {
        snprintf(text, sizeof(text), "%s\n", arducam_last_error());
        http_reply_text(req, 502, text);
    }
}

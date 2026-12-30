/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/* cam_http implementation. See cam_http.h.
 *
 * Each viewer's connection has its own task (the HTTP server's). A task
 * that wants a picture takes the lock, tells the camera to take one,
 * and copies it from the camera's memory to its connection, CHUNK bytes
 * at a time. The lock is held for the whole picture, so a viewer on a
 * slow connection also slows the others.
 *
 * A stream of JPEGs works one picture ahead where it can. Waiting for
 * the sensor takes one to two of its pictures (67 to 134 ms at half its
 * clock) and sending takes about as long, and the camera's memory holds
 * one picture, so the next one cannot be started before this one is out
 * of it. A JPEG of up to AHEAD_BYTES is therefore read into this
 * device's memory whole, the next picture is started, and the sensor
 * makes it while the first one is sent. Larger JPEGs, single pictures
 * and YUYV go the direct way. */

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

/* Working one picture ahead: the largest JPEG that is read into memory
 * whole, and the bytes of it that go to the network in one step. The
 * JPEGs measured were 10 to 19 KB at 640 x 480 and about 24 KB at
 * 800 x 600. */
#define AHEAD_BYTES         (40u * 1024u)
#define AHEAD_PIECE         8192u

/* A picture started ahead is sent only if it is collected within this
 * time. A viewer who was away longer gets a new one, not an old one. */
#define AHEAD_STALE_MS      300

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
static uint8_t *s_pic;                  /* AHEAD_BYTES for one JPEG, or NULL */
static bool s_ahead = true;             /* work one picture ahead where possible */
static bool s_started;                  /* the next picture was started ... */
static uint64_t s_started_at;           /* ... at this time */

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
    s_started = false;
    /* Without this memory the pictures go the direct way, which is slower
     * and no failure. */
    if (s_jpeg && s_pic == NULL) {
        s_pic = malloc(AHEAD_BYTES);
    }
    s_cam = cam;
    return true;
}

void cam_http_ahead(bool on)
{
    s_ahead = on;
}

/* Milliseconds since `since`, for the counts. */
static uint16_t ms_since(uint64_t since)
{
    uint64_t ms = osal_time_ms() - since;
    return ms > 0xFFFF ? 0xFFFF : (uint16_t)ms;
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
                 "Cache-Control: no-store\r\nX-Cam: gain_x16=%u exposure=%u luma=%u clock_div=%u wb_r=%u wb_b=%u "
                 "wb_state=%u tnr_on=%u\r\n",
                 st.gain_x16, st.exposure, st.luma, st.clock_div, st.wb_r, st.wb_b, st.wb_state, st.denoise);
    }
    /* One picture ahead: only for a stream of JPEGs that asks for its
     * pictures quickly enough for none of them to get old. */
    bool ahead = part && s_jpeg && s_ahead && s_pic != NULL && s_period_ms <= AHEAD_STALE_MS;
    uint64_t t0 = osal_time_ms();
    bool got = false;
    if (s_started) {
        /* The picture that was started while the one before was sent. If
         * it cannot be used, the capture below starts a new one. */
        s_started = false;
        got = ahead && t0 - s_started_at <= AHEAD_STALE_MS && arducam_capture_wait(s_cam, CAPTURE_TIMEOUT_MS, &bytes);
    }
    /* A YUYV picture of another length would shift every picture after
     * it in a stream that has nothing between its pictures. */
    if ((!got && !arducam_capture(s_cam, CAPTURE_TIMEOUT_MS, &bytes)) || (!s_jpeg && bytes != s_raw_bytes)) {
        s_stats.failures++;
        osal_mutex_unlock(s_lock);
        return NO_PICTURE;
    }
    uint16_t wait_ms = ms_since(t0), read_ms = 0;
    const uint8_t *pic = NULL;
    if (ahead && bytes <= AHEAD_BYTES) {
        /* Out of the camera's memory, so that the sensor can fill it with
         * the next picture while this one is sent. In whole words. */
        uint64_t t1 = osal_time_ms();
        if (!arducam_fifo_read(s_cam, s_pic, (bytes + 3u) & ~3u)) {
            s_stats.failures++;
            osal_mutex_unlock(s_lock);
            return NO_PICTURE;
        }
        read_ms = ms_since(t1);
        pic = s_pic;
        /* If this fails, the next picture is taken the usual way and its
         * failure is counted there. */
        s_started = arducam_capture_start(s_cam);
        s_started_at = osal_time_ms();
    }
    uint64_t t2 = osal_time_ms();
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
    for (uint32_t at = 0; pic != NULL && ok && at < bytes;) {
        uint32_t n = bytes - at < AHEAD_PIECE ? bytes - at : AHEAD_PIECE;
        ok = http_reply_write(req, pic + at, n);
        at += n;
    }
    for (uint32_t left = pic != NULL ? 0 : bytes; ok && left > 0;) {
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
        s_stats.wait_ms = wait_ms;
        s_stats.read_ms = read_ms;
        s_stats.send_ms = ms_since(t2);
        s_stats.ahead = pic != NULL;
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
    static const char *const NAME[] = { "slow", "ae", "gain", "wb", "warm", "mains", "expo", "tnr", "linehz" };
    enum { NAMES = sizeof(NAME) / sizeof(NAME[0]) };
    char value[12], text[464];
    long measured = -1;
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
    /* measure=SECONDS: count the sensor's pictures for that long, for the
     * setting cam.linehz. No picture can be taken meanwhile. */
    if (http_req_param(req, "measure", value, sizeof(value))) {
        int seconds = atoi(value);
        measured = seconds >= 1 && seconds <= 10 ? arducam_measure_line_rate(s_cam, (uint32_t)seconds * 1000u) : -1;
        if (measured < 0) {
            snprintf(text, sizeof(text), "not measured: measure is 1 to 10 seconds. %s\n",
                     seconds >= 1 && seconds <= 10 ? arducam_last_error() : "");
            osal_mutex_unlock(s_lock);
            http_reply_text(req, seconds >= 1 && seconds <= 10 ? 502 : 400, text);
            return;
        }
    }
    if (http_req_param(req, "reset", value, sizeof(value)) || http_req_param(req, "calibrate", value, sizeof(value)) ||
        measured >= 0) {
        s_started = false;      /* a picture started ahead is from before: not sent */
    }
    arducam_get_tune(s_cam, &tune);
    int now[NAMES] = { tune.slow, tune.ae_level, tune.gain_max, tune.awb, tune.warm,
                       tune.mains, tune.ae, tune.denoise, tune.line_hz };
    bool change = false, ok = true, ahead = s_ahead;
    /* ahead=0 or 1: work one picture ahead or not (the top of this file).
     * Not one of the sensor's limits, so it is kept here. */
    if (http_req_param(req, "ahead", value, sizeof(value))) {
        ok = (value[0] == '0' || value[0] == '1') && value[1] == '\0';
        ahead = value[0] == '1';
    }
    for (int i = 0; i < NAMES; i++) {
        if (http_req_param(req, NAME[i], value, sizeof(value))) {
            char *end;
            long n = strtol(value, &end, 10);
            /* The last one is a line rate; all others fit a byte. */
            ok = ok && end != value && *end == '\0' && n >= -128 && n <= (i == NAMES - 1 ? 65535 : 255);
            now[i] = (int)n;
            change = true;
        }
    }
    if (ok && change) {
        s_started = false;      /* as above */
        tune = (arducam_tune_t){
            .ae_level = (int8_t)now[1], .gain_max = (uint8_t)now[2], .slow = (uint8_t)now[0],
            .awb = (uint8_t)now[3], .warm = (uint8_t)now[4], .mains = (uint8_t)now[5],
            .ae = (uint8_t)now[6], .denoise = (uint8_t)now[7], .line_hz = (uint16_t)now[8],
        };
        ok = now[1] >= -2 && now[1] <= 2 && arducam_set_tune(s_cam, &tune);
    }
    if (!ok) {
        snprintf(text, sizeof(text),
                 "not changed: slow 1, 2 or 4; ae -2 to 2; gain 2 to 128; wb 0 to 6; warm 0 to 4; mains 0, 50 or 60; "
                 "expo 0 or 1; tnr 0 or 1; linehz 0 or 14000 to 27000; ahead 0 or 1. %s\n",
                 change ? arducam_last_error() : "");
        osal_mutex_unlock(s_lock);
        http_reply_text(req, 400, text);
        return;
    }
    s_ahead = ahead;
    bool read = arducam_get_status(s_cam, &st);
    osal_mutex_unlock(s_lock);
    int len = snprintf(text, sizeof(text),
             "slow=%d\nae=%d\ngain=%d\nwb=%d\nwarm=%d\nmains=%d\nexpo=%d\ntnr=%d\nlinehz=%u\n"
             "sensor=%s\ngain_x16=%u\nexposure=%u\nluma=%u\nclock_div=%u\n"
             "wb_r=%u\nwb_b=%u\nwb_state=%u\n"
             "frame_lines=%u\nflicker_x16=%u\nflickers=%u\nline_hz=%u\ntnr_on=%u\nahead=%d\n",
             tune.slow, tune.ae_level, tune.gain_max, tune.awb, tune.warm, tune.mains, tune.ae, tune.denoise,
             tune.line_hz, read ? "ok" : "no answer",
             st.gain_x16, st.exposure, st.luma, st.clock_div, st.wb_r, st.wb_b, st.wb_state,
             st.frame_lines, st.flicker_x16, st.flickers, st.line_hz, st.denoise, ahead);
    if (measured >= 0 && len > 0 && len < (int)sizeof(text)) {
        snprintf(text + len, sizeof(text) - (size_t)len, "measured_line_hz=%ld\n", measured);
    }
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
    /* Two registers are not written here. 0xFF selects the bank, which is
     * the parameter b. 0x11 of the sensor is its clock: divided by 8
     * (0x07) the sensor took no more register writes. */
    if (http_req_param(req, "v", v, sizeof(v)) && (reg == 0xFF || (bank == ARDUCAM_BANK_SENSOR && reg == 0x11))) {
        http_reply_text(req, 400, "not written: the bank is the parameter b, and the sensor's clock is /cam?slow=\n");
        return;
    }
    if (count < 1 || count > 64 || reg + (unsigned)count > 256 || !osal_mutex_lock(s_lock, LOCK_TIMEOUT_MS)) {
        http_reply_text(req, 400, "n is 1 to 64 and must stay below register 0x100, or the camera is busy\n");
        return;
    }
    bool write = http_req_param(req, "v", v, sizeof(v));
    if (write) {
        s_started = false;      /* as in /cam: not a picture from before the write */
    }
    bool ok = !write || arducam_sensor_write(s_cam, bank, (uint8_t)reg, (uint8_t)strtoul(v, NULL, 16));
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

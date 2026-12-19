/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/* stream_http implementation. See stream_http.h.
 *
 * Two kinds of task meet here. Each viewer's connection has its task (the
 * HTTP server's), which runs stream_http_handler(): it registers the
 * viewer and then only waits. The pipeline's task calls the sink
 * functions, which write to every registered viewer. The lock is held
 * for the length of a picture, so a viewer is never added or removed in
 * the middle of one. */

#include "stream_http.h"

#include <string.h>

#include "osal.h"

typedef enum {
    SLOT_FREE,
    SLOT_WAITING,       /* connected; starts at the next key picture */
    SLOT_LIVE,          /* receiving pictures */
    SLOT_FAILED,        /* a write failed; its handler is about to leave */
} slot_state_t;

typedef struct {
    http_req_t *req;
    volatile slot_state_t state;    /* changed under the lock; the handler looks at it without */
} slot_t;

static osal_mutex_t s_lock;
static slot_t s_slots[STREAM_HTTP_VIEWERS];
static volatile int s_viewers;      /* slots waiting or live; changed under the lock, read without */
static const uint8_t *s_init;       /* the stream's init segment */
static size_t s_init_len;
static bool s_key_wanted;

/* ---- The sink: called by the pipeline's task --------------------------- */

static void send(slot_t *slot, const uint8_t *data, size_t len)
{
    if (!http_reply_write(slot->req, data, len)) {
        slot->state = SLOT_FAILED;
        s_viewers--;
    }
}

static void sink_init(video_sink_t *sink, const uint8_t *data, size_t len)
{
    (void)sink;
    osal_mutex_lock(s_lock, OSAL_WAIT_FOREVER);
    s_init = data;
    s_init_len = len;
    osal_mutex_unlock(s_lock);
}

static void sink_begin(video_sink_t *sink, bool key, size_t total_len)
{
    (void)sink;
    (void)total_len;
    osal_mutex_lock(s_lock, OSAL_WAIT_FOREVER);        /* until sink_end() */
    for (int i = 0; i < STREAM_HTTP_VIEWERS; i++) {
        slot_t *slot = &s_slots[i];
        if (slot->state == SLOT_WAITING && key && s_init != NULL) {
            slot->state = SLOT_LIVE;
            send(slot, s_init, s_init_len);
        }
    }
}

static void sink_write(video_sink_t *sink, const uint8_t *data, size_t len)
{
    (void)sink;
    for (int i = 0; i < STREAM_HTTP_VIEWERS; i++) {
        if (s_slots[i].state == SLOT_LIVE) {
            send(&s_slots[i], data, len);
        }
    }
}

static void sink_end(video_sink_t *sink)
{
    (void)sink;
    osal_mutex_unlock(s_lock);
}

static bool sink_wanted(video_sink_t *sink)
{
    (void)sink;
    return stream_http_viewers() > 0;
}

static bool sink_key_wanted(video_sink_t *sink)
{
    (void)sink;
    osal_mutex_lock(s_lock, OSAL_WAIT_FOREVER);
    bool wanted = s_key_wanted;
    s_key_wanted = false;
    osal_mutex_unlock(s_lock);
    return wanted;
}

video_sink_t *stream_http_sink(void)
{
    static video_sink_t sink = {
        .init = sink_init, .begin = sink_begin, .write = sink_write, .end = sink_end,
        .wanted = sink_wanted, .key_wanted = sink_key_wanted,
    };
    if (s_lock == NULL) {
        s_lock = osal_mutex_create();
    }
    return s_lock != NULL ? &sink : NULL;
}

/* Does not take the lock: that is held for as long as a picture takes to
 * send, and a caller may be the one the picture is waiting for. */
int stream_http_viewers(void)
{
    return s_viewers;
}

/* ---- The handler: one task per viewer ---------------------------------- */

void stream_http_handler(http_req_t *req, void *arg)
{
    slot_t *slot = NULL;
    (void)arg;

    if (s_lock == NULL) {
        http_reply_text(req, 503, "the video stream is not running\n");
        return;
    }
    if (strcmp(http_req_method(req), "HEAD") == 0) {
        /* Only the headers are wanted: no viewer to serve. */
        http_reply_begin(req, 200, "video/mp4", "Cache-Control: no-store\r\n", HTTP_LENGTH_UNTIL_CLOSE);
        return;
    }
    osal_mutex_lock(s_lock, OSAL_WAIT_FOREVER);
    for (int i = 0; i < STREAM_HTTP_VIEWERS && slot == NULL; i++) {
        if (s_slots[i].state == SLOT_FREE) {
            slot = &s_slots[i];
        }
    }
    /* The headers go out before the pipeline can see the viewer. */
    if (slot != NULL &&
        http_reply_begin(req, 200, "video/mp4", "Cache-Control: no-store\r\n", HTTP_LENGTH_UNTIL_CLOSE)) {
        slot->req = req;
        slot->state = SLOT_WAITING;
        s_viewers++;
        s_key_wanted = true;
    } else if (slot != NULL) {
        slot = NULL;            /* the viewer left before it began */
        req = NULL;
    }
    osal_mutex_unlock(s_lock);
    if (slot == NULL) {
        if (req != NULL) {
            http_reply_text(req, 503, "too many viewers\n");
        }
        return;
    }

    /* The pipeline's task does the sending. Stay until it reports a
     * failed write (the viewer has gone) or the server stops. */
    while (slot->state != SLOT_FAILED && !http_req_stopping(req)) {
        osal_sleep_ms(100);
    }
    osal_mutex_lock(s_lock, OSAL_WAIT_FOREVER);
    if (slot->state != SLOT_FAILED) {
        s_viewers--;            /* the server is stopping; a failed one was counted out already */
    }
    slot->state = SLOT_FREE;
    slot->req = NULL;
    osal_mutex_unlock(s_lock);
}

/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/* net_ws_h2: WebSockets as streams of one HTTP/2 connection (RFC 8441).
 *
 * A WebSocket begins with a CONNECT request that names the protocol
 * "websocket". From the server's reply (status 200) on, the DATA frames of
 * that stream carry, in both directions, the bytes a TCP connection would
 * carry. net_ws does the WebSocket framing on top through ws_attach(), as
 * it does on a TCP connection: here are only the streams.
 *
 * One task for each connection receives. It hands what arrives to nghttp2,
 * whose callbacks put it into the buffer of the stream it belongs to. The
 * tasks that use the WebSockets send directly.
 *
 * One lock guards the connection, the nghttp2 session and all streams.
 * Tasks get it in the order in which they asked for it, whatever their
 * priority. Nobody holds it while waiting for the network, neither for data
 * nor for room to send. When the network takes no more, the rest of the
 * frame stays in h2->out. One task waits for room and goes on from there,
 * for all: one that has something to send itself, or the receiving task.
 *
 * Receiving: the server may send only as much as fits into a stream's
 * buffer, and gets permission for more when the app has read. For the
 * connection as a whole permission is renewed at once. So a stream that is
 * not read does not stop the others.
 *
 * Sending: net_ws hands over a message in pieces of WS_TX_BUFFER bytes.
 * The pieces of all streams go out in the order in which they came, so a
 * short message does not wait for the end of a long one. nghttp2 would
 * prefer the stream that was opened first; it learns of a piece only when
 * its turn has come. */

#include "net_ws_h2.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <nghttp2/nghttp2.h>

#include "net_conn.h"
#include "net_http.h"
#include "net_socket.h"
#include "osal.h"

#define RX_SIZE          2048   /* bytes taken from the network per read */
#define SEND_TABLE_SIZE  512    /* header compression: memory for request headers already sent */
#define TASK_STACK       4096
#define TASK_PRIORITY    6      /* above the tasks that use the WebSockets */
#define LINE_PLACES      8      /* tasks that can wait in line for the lock at a time, see lock() */
#define WAIT_SLICE_MS    200    /* longest wait for the network without a look at what else has changed */
#define END_WAIT_MS      500    /* for the server to end its side of a stream */

typedef struct stream {
    struct stream *next;
    ws_h2_t *h2;
    ws_t *ws;                   /* the WebSocket on it, once it is open */
    int32_t id;
    osal_queue_t event;         /* one item: something below has changed */
    osal_queue_t wake;          /* where that is reported: event, or another stream's during ws_h2_wait() */

    int status;                 /* of the server's reply; 0: none yet */
    bool rx_end;                /* the server has ended its side */
    bool closed;                /* nghttp2 is done with the stream */
    uint32_t error;             /* its error code then; 0 for a normal end */

    const uint8_t *tx;          /* what stream_send() still has to send */
    size_t tx_left;
    bool tx_end;                /* end our side after that */
    uint64_t tx_place;          /* its place in the line of those that want to send; 0: not in it */
    bool tx_waits;              /* its task waits for another one to send for it */

    size_t rx_start;            /* received and not read yet: a ring in rx */
    size_t rx_len;
    uint8_t rx[WS_H2_RX_BUFFER];
} stream_t;

struct ws_h2 {
    net_conn_t *conn;
    nghttp2_session *session;
    osal_mutex_t guard;         /* held for a moment only: guards held and the line */
    bool held;                  /* a task has the lock */
    osal_queue_t place[LINE_PLACES];    /* one item: the lock is handed to the task waiting here */
    uint8_t line[LINE_PLACES];  /* the places of the waiting tasks, first come first, a ring */
    uint8_t line_start;
    uint8_t line_len;
    uint8_t places_used;        /* one bit for each place */
    osal_queue_t task_done;     /* one item: the receiving task has ended */
    uint32_t timeout_ms;
    bool tls;
    char authority[HTTP_HOST_MAX + 8];

    bool settings_seen;         /* the server's settings have arrived: it speaks HTTP/2 */
    bool settings_accepted;     /* the server has confirmed ours */
    bool not_http2;             /* what arrived instead was not HTTP/2 */
    bool goaway;                /* the server takes no new streams */
    bool stopping;              /* ws_h2_close() was called */

    bool down;                  /* the connection has ended */
    bool down_by_server;        /* by the server closing it, not by a failure */
    char reason[96];

    const uint8_t *out;         /* the part of a frame that the network has not taken yet */
    size_t out_left;
    int32_t out_id;             /* the stream whose data is in it; 0: none */
    uint64_t out_since;         /* when the network last took something, or should have */
    uint64_t places;            /* given out so far, see tx_place */
    unsigned watchers;          /* tasks that wait until the network takes more */

    stream_t *streams;
    uint8_t rx[RX_SIZE];
};

static uint32_t ms_left(uint64_t deadline)
{
    uint64_t now = osal_time_ms();
    return now < deadline ? (uint32_t)(deadline - now) : 0;
}

/* The lock is handed on in the order in which tasks asked for it.
 * FreeRTOS gives a mutex to the waiting task with the highest priority, and
 * a task that gives it back and wants it again at once gets it before the
 * others. On the board, a task of priority 1 next to two of priority 3 and 4
 * that sent all the time waited up to 1.3 s for a mutex that nobody held for
 * more than 12 ms, while the others took it 475 times. So the lock here is
 * not a mutex: unlock() hands it straight to the first task in line. Each
 * waiting task has a place of its own, a queue on which it waits. If more
 * tasks wait than there are places, the others try again at the next tick
 * (10 ms unless CONFIG_FREERTOS_HZ is raised), and only they can be passed.
 *
 * What a mutex does and this lock does not: lend the task that holds it the
 * priority of those that wait. A task that has the lock and is kept from
 * running, because tasks of higher priority are busy with other work, holds
 * up every task that waits for the lock, the receiving task too. The lock
 * is held for moments only (the 12 ms above), never across a wait. */
_Static_assert(LINE_PLACES <= 8, "places_used has one bit for each place");

static void lock(ws_h2_t *h2)
{
    for (;;) {
        osal_mutex_lock(h2->guard, OSAL_WAIT_FOREVER);
        if (!h2->held) {
            h2->held = true;
            osal_mutex_unlock(h2->guard);
            return;
        }
        int place = -1;
        for (int i = 0; i < LINE_PLACES && place < 0; i++) {
            place = (h2->places_used & (1u << i)) ? -1 : i;
        }
        if (place >= 0) {
            h2->places_used |= (uint8_t)(1u << place);
            h2->line[(h2->line_start + h2->line_len) % LINE_PLACES] = (uint8_t)place;
            h2->line_len++;
        }
        osal_mutex_unlock(h2->guard);
        if (place < 0) {
            osal_sleep_ms(1);
            continue;
        }
        uint8_t one;
        osal_queue_recv(h2->place[place], &one, OSAL_WAIT_FOREVER);    /* now this task has the lock */
        osal_mutex_lock(h2->guard, OSAL_WAIT_FOREVER);
        h2->places_used &= (uint8_t)~(1u << place);
        osal_mutex_unlock(h2->guard);
        return;
    }
}

static void unlock(ws_h2_t *h2)
{
    osal_mutex_lock(h2->guard, OSAL_WAIT_FOREVER);
    if (h2->line_len > 0) {
        const uint8_t one = 1;
        uint8_t place = h2->line[h2->line_start];
        h2->line_start = (uint8_t)((h2->line_start + 1) % LINE_PLACES);
        h2->line_len--;
        osal_queue_send(h2->place[place], &one, OSAL_NO_WAIT);     /* held stays true: it is handed on */
    } else {
        h2->held = false;
    }
    osal_mutex_unlock(h2->guard);
}

/* ---- Everything from here to "The receiving task" runs with the lock held */

static void signal_queue(osal_queue_t q)
{
    const uint8_t one = 1;
    osal_queue_send(q, &one, OSAL_NO_WAIT);     /* full: it is signalled already */
}

static void changed(stream_t *s)
{
    signal_queue(s->wake);
}

/* The stream has something to send: flush() comes to it in its turn. */
static void queue_up(stream_t *s)
{
    s->tx_place = ++s->h2->places;
}

/* The connection has ended: every stream is told. It stays in memory until
 * ws_h2_close(). */
static void connection_down(ws_h2_t *h2, bool by_server, const char *reason)
{
    if (h2->down) {
        return;
    }
    h2->down = true;
    h2->down_by_server = by_server;
    snprintf(h2->reason, sizeof(h2->reason), "%s", reason);
    for (stream_t *s = h2->streams; s != NULL; s = s->next) {
        changed(s);
    }
}

static void library_failed(ws_h2_t *h2, int rv)
{
    char text[64];
    snprintf(text, sizeof(text), "HTTP/2 failed (nghttp2: %s)", nghttp2_strerror(rv));
    /* The callbacks below fail for no other reason. */
    bool memory = rv == NGHTTP2_ERR_NOMEM || rv == NGHTTP2_ERR_CALLBACK_FAILURE;
    connection_down(h2, false, memory ? "out of memory" : text);
}

/* The next stream in line has its turn. False if there is none. */
static bool next_turn(ws_h2_t *h2)
{
    stream_t *next = NULL;
    for (stream_t *s = h2->streams; s != NULL; s = s->next) {
        if (s->tx_place != 0 && (next == NULL || s->tx_place < next->tx_place)) {
            next = s;
        }
    }
    if (next == NULL) {
        return false;
    }
    next->tx_place = 0;
    if (nghttp2_session_resume_data(h2->session, next->id) == NGHTTP2_ERR_NOMEM) {
        library_failed(h2, NGHTTP2_ERR_NOMEM);
    }
    /* Other errors: the stream is gone, or nghttp2 asks it anyway. */
    return true;
}

static stream_t *find(nghttp2_session *session, int32_t stream_id)
{
    return nghttp2_session_get_stream_user_data(session, stream_id);    /* NULL: not one of ours any more */
}

/* Send what there is to send, as much as the network takes now. */
static void flush(ws_h2_t *h2)
{
    while (!h2->down) {
        if (h2->out_left == 0) {
            h2->out_id = 0;     /* read_tx() sets it */
            nghttp2_ssize n = nghttp2_session_mem_send2(h2->session, &h2->out);
            if (n < 0) {
                library_failed(h2, (int)n);
                return;
            }
            if (n == 0 && next_turn(h2)) {
                continue;
            }
            if (n == 0) {
                if (!nghttp2_session_want_read(h2->session) && !nghttp2_session_want_write(h2->session)) {
                    connection_down(h2, h2->goaway, h2->goaway ? "the server ended the HTTP/2 connection"
                                                               : "the HTTP/2 connection ended after a protocol error");
                }
                return;
            }
            h2->out_left = (size_t)n;
            h2->out_since = osal_time_ms();
        }
        int sent = net_conn_send_some(h2->conn, h2->out, h2->out_left);
        if (sent < 0) {
            connection_down(h2, false, net_last_error());
        } else if (sent > 0) {
            h2->out += sent;
            h2->out_left -= (size_t)sent;
            h2->out_since = osal_time_ms();
            stream_t *s = (h2->out_left == 0) ? find(h2->session, h2->out_id) : NULL;
            if (s != NULL) {
                changed(s);     /* its data is out */
            }
        } else {
            if (osal_time_ms() - h2->out_since >= h2->timeout_ms) {
                connection_down(h2, false, "timed out");
            }
            return;
        }
    }
}

/* Take in what has arrived. False if there was nothing, or the connection
 * has ended. */
static bool receive(ws_h2_t *h2)
{
    int n = net_conn_recv(h2->conn, h2->rx, sizeof(h2->rx), 0);
    if (n == NET_TIMEOUT) {
        return false;
    }
    if (n <= 0) {
        connection_down(h2, n == NET_CLOSED,
                        n == NET_CLOSED ? "the server closed the connection" : net_last_error());
        return false;
    }
    nghttp2_ssize used = nghttp2_session_mem_recv2(h2->session, h2->rx, (size_t)n);
    if (used < 0) {
        library_failed(h2, (int)used);
        return false;
    }
    if (h2->not_http2) {
        connection_down(h2, false, "the server does not speak HTTP/2 on this port");
        return false;
    }
    flush(h2);
    return !h2->down;
}

/* Give the lock to others until the stream reports a change. False when the
 * deadline has passed. */
static bool wait_change(stream_t *s, uint64_t deadline)
{
    uint32_t left = ms_left(deadline);
    uint8_t one;
    unlock(s->h2);
    osal_queue_recv(s->event, &one, left);
    lock(s->h2);
    return left > 0;
}

/* Give the lock to others until the network has brought something or, if it
 * still has to take something, until it takes more. Then go on sending. */
static void wait_network(ws_h2_t *h2, int what, uint32_t timeout_ms)
{
    unsigned watcher = (what & NET_WRITABLE) ? 1 : 0;
    h2->watchers += watcher;
    unlock(h2);
    int ready = net_conn_wait(h2->conn, what, timeout_ms);
    lock(h2);
    h2->watchers -= watcher;
    if (ready < 0) {
        connection_down(h2, false, net_last_error());
    }
    if (h2->out_left > 0) {
        flush(h2);
    }
}

/* For a task that has something to send: give the lock to others until that
 * has come further. If the network takes no more now and nobody waits for
 * it to do so, this task does. False when the deadline has passed. */
static bool wait_progress(stream_t *s, uint64_t deadline)
{
    ws_h2_t *h2 = s->h2;
    if (h2->out_left == 0 || h2->watchers > 0) {
        s->tx_waits = true;
        bool in_time = wait_change(s, deadline);
        s->tx_waits = false;
        return in_time;
    }
    uint32_t left = ms_left(deadline);
    wait_network(h2, NET_WRITABLE, left < WAIT_SLICE_MS ? left : WAIT_SLICE_MS);
    return left > 0;
}

/* This task is done. If the network has not taken everything and nobody
 * looks after that, wake one that waits for it. (The receiving task would
 * notice too, but later.) */
static void hand_over(ws_h2_t *h2)
{
    if (h2->out_left == 0 || h2->watchers > 0) {
        return;
    }
    for (stream_t *s = h2->streams; s != NULL; s = s->next) {
        if (s->tx_waits) {
            changed(s);
            return;
        }
    }
}

/* ---- What nghttp2 tells us (callbacks) ---------------------------------- */

static int on_header(nghttp2_session *session, const nghttp2_frame *frame,
                     const uint8_t *name, size_t namelen, const uint8_t *value, size_t valuelen,
                     uint8_t flags, void *user_data)
{
    (void)flags;
    (void)user_data;
    stream_t *s = find(session, frame->hd.stream_id);
    /* nghttp2 has checked that a status is three digits. */
    if (s != NULL && namelen == 7 && memcmp(name, ":status", 7) == 0 && valuelen == 3) {
        int status = (value[0] - '0') * 100 + (value[1] - '0') * 10 + (value[2] - '0');
        s->status = status >= 200 ? status : 0;     /* 1xx: the real reply follows */
    }
    return 0;
}

static int on_frame_recv(nghttp2_session *session, const nghttp2_frame *frame, void *user_data)
{
    ws_h2_t *h2 = user_data;
    stream_t *s;
    switch (frame->hd.type) {
    case NGHTTP2_SETTINGS:
        if (frame->hd.flags & NGHTTP2_FLAG_ACK) {
            h2->settings_accepted = true;
        } else {
            h2->settings_seen = true;
        }
        break;
    case NGHTTP2_GOAWAY:
        h2->goaway = true;
        break;
    case NGHTTP2_HEADERS:
    case NGHTTP2_DATA:
        s = find(session, frame->hd.stream_id);
        if (s != NULL) {
            s->rx_end = s->rx_end || (frame->hd.flags & NGHTTP2_FLAG_END_STREAM) != 0;
            changed(s);
        }
        break;
    default:
        break;
    }
    return 0;
}

static int on_data_chunk(nghttp2_session *session, uint8_t flags, int32_t stream_id,
                         const uint8_t *data, size_t len, void *user_data)
{
    (void)flags;
    (void)user_data;
    if (nghttp2_session_consume_connection(session, len) != 0) {
        return NGHTTP2_ERR_CALLBACK_FAILURE;
    }
    stream_t *s = find(session, stream_id);
    if (s == NULL) {
        return 0;
    }
    if (len > sizeof(s->rx) - s->rx_len) {
        /* Only a server that ignores flow control gets here. */
        int rv = nghttp2_submit_rst_stream(session, NGHTTP2_FLAG_NONE, stream_id, NGHTTP2_FLOW_CONTROL_ERROR);
        return rv == 0 ? 0 : NGHTTP2_ERR_CALLBACK_FAILURE;
    }
    size_t at = (s->rx_start + s->rx_len) % sizeof(s->rx);
    size_t first = sizeof(s->rx) - at;
    if (first > len) {
        first = len;
    }
    memcpy(s->rx + at, data, first);
    memcpy(s->rx, data + first, len - first);
    s->rx_len += len;
    changed(s);
    return 0;
}

static int on_stream_close(nghttp2_session *session, int32_t stream_id, uint32_t error_code, void *user_data)
{
    (void)user_data;
    stream_t *s = find(session, stream_id);
    if (s != NULL) {
        s->closed = true;
        s->error = error_code;
        changed(s);
    }
    return 0;
}

static int on_error(nghttp2_session *session, int lib_error_code, const char *msg, size_t len, void *user_data)
{
    ws_h2_t *h2 = user_data;
    (void)session;
    (void)msg;
    (void)len;
    if (lib_error_code == NGHTTP2_ERR_SETTINGS_EXPECTED) {
        h2->not_http2 = true;
    }
    return 0;
}

/* nghttp2 asks what a stream has to send. */
static nghttp2_ssize read_tx(nghttp2_session *session, int32_t stream_id, uint8_t *buf, size_t length,
                             uint32_t *data_flags, nghttp2_data_source *source, void *user_data)
{
    ws_h2_t *h2 = user_data;
    (void)source;
    stream_t *s = find(session, stream_id);
    if (s == NULL || (s->tx_left == 0 && !s->tx_end)) {
        return NGHTTP2_ERR_DEFERRED;    /* nothing now: next_turn() continues it */
    }
    h2->out_id = stream_id;
    size_t n = (s->tx_left < length) ? s->tx_left : length;
    if (n > 0) {
        memcpy(buf, s->tx, n);
        s->tx += n;
        s->tx_left -= n;
    }
    if (s->tx_left == 0 && s->tx_end) {
        *data_flags |= NGHTTP2_DATA_FLAG_EOF;
    }
    return (nghttp2_ssize)n;
}

/* ---- A stream as the transport of a ws_t (ws_io_t) ---------------------- */

static bool is_over(const stream_t *s)
{
    return s->rx_end || s->closed || s->h2->down;
}

/* Has the network not taken all of the stream's data yet? */
static bool is_sending(const stream_t *s)
{
    const ws_h2_t *h2 = s->h2;
    return !s->closed && !h2->down && (s->tx_left > 0 || (h2->out_left > 0 && h2->out_id == s->id));
}

/* Did the server accept the WebSocket? */
static bool is_accepted(const stream_t *s)
{
    return s->status >= 200 && s->status < 300;
}

/* Record why a stream is over. Returns NET_CLOSED for an orderly end. */
static int explain_end(const stream_t *s)
{
    const ws_h2_t *h2 = s->h2;
    if (s->closed && s->error != 0) {
        /* When the connection fails, nghttp2 may reset the stream first. */
        if (h2->down && !h2->down_by_server) {
            net_set_errorf("%s", h2->reason);
        } else {
            net_set_errorf("the WebSocket's stream was reset (%s)", nghttp2_http2_strerror(s->error));
        }
        return NET_ERROR;
    }
    if (s->rx_end || s->closed) {
        net_set_error("the server ended the WebSocket's stream");
        return NET_CLOSED;
    }
    net_set_errorf("%s", h2->reason);
    return h2->down_by_server ? NET_CLOSED : NET_ERROR;
}

/* End a stream at once, in both directions. */
static void reset(stream_t *s)
{
    ws_h2_t *h2 = s->h2;
    int rv = nghttp2_submit_rst_stream(h2->session, NGHTTP2_FLAG_NONE, s->id, NGHTTP2_CANCEL);
    if (rv != 0) {
        library_failed(h2, rv);
    }
    flush(h2);
}

static int stream_recv(void *ctx, void *buf, size_t cap, uint32_t timeout_ms)
{
    stream_t *s = ctx;
    ws_h2_t *h2 = s->h2;
    uint64_t deadline = osal_time_ms() + timeout_ms;
    int result;

    lock(h2);
    while (s->rx_len == 0 && !is_over(s) && wait_change(s, deadline)) {
    }
    if (s->rx_len > 0) {
        size_t n = sizeof(s->rx) - s->rx_start;     /* up to the end of the ring */
        if (n > s->rx_len) {
            n = s->rx_len;
        }
        if (n > cap) {
            n = cap;
        }
        memcpy(buf, s->rx + s->rx_start, n);
        s->rx_start = (s->rx_start + n) % sizeof(s->rx);
        s->rx_len -= n;
        if (!is_over(s)) {
            /* The server may send that much more. nghttp2 tells it once
             * half the buffer has been read, not every time. */
            int rv = nghttp2_session_consume_stream(h2->session, s->id, n);
            if (rv != 0) {
                library_failed(h2, rv);
            }
            flush(h2);
        }
        result = (int)n;
    } else if (is_over(s)) {
        result = explain_end(s);
    } else {
        net_set_error("timed out");
        result = NET_TIMEOUT;
    }
    hand_over(h2);
    unlock(h2);
    return result;
}

static bool stream_send(void *ctx, const void *data, size_t len, uint32_t timeout_ms)
{
    stream_t *s = ctx;
    ws_h2_t *h2 = s->h2;
    uint64_t deadline = osal_time_ms() + timeout_ms;

    lock(h2);
    if (!s->closed && !h2->down) {
        s->tx = data;
        s->tx_left = len;
        queue_up(s);
        flush(h2);
        /* What is left waits for room in the network, or until the server
         * allows more. In the second case the receiving task sends it. */
        while (is_sending(s) && wait_progress(s, deadline)) {
        }
    }
    bool late = is_sending(s);
    bool ok = !late && !s->closed && !h2->down;
    s->tx = NULL;
    s->tx_left = 0;
    if (late) {
        reset(s);       /* part of a frame may be out: the stream is of no use now */
        net_set_error("timed out");
    } else if (!ok) {
        explain_end(s);
    }
    hand_over(h2);
    unlock(h2);
    return ok;
}

/* End a stream and free it. */
static void stream_close(void *ctx)
{
    stream_t *s = ctx;
    ws_h2_t *h2 = s->h2;

    lock(h2);
    if (s->id > 0 && !s->closed && !h2->down && (is_accepted(s) || s->rx_end)) {
        /* An orderly end has both sides ending theirs. */
        s->tx_end = true;
        queue_up(s);
        flush(h2);
        uint64_t deadline = osal_time_ms() + END_WAIT_MS;
        while (!s->closed && !h2->down && wait_progress(s, deadline)) {
        }
    }
    if (s->id > 0 && !s->closed && !h2->down) {
        reset(s);
    }
    if (s->id > 0) {
        nghttp2_session_set_stream_user_data(h2->session, s->id, NULL);
    }
    for (stream_t **p = &h2->streams; *p != NULL; p = &(*p)->next) {
        if (*p == s) {
            *p = s->next;
            break;
        }
    }
    hand_over(h2);
    unlock(h2);
    osal_queue_delete(s->event);
    free(s);
}

/* ---- Opening a WebSocket ------------------------------------------------ */

static void set_header(nghttp2_nv *nv, const char *name, size_t namelen, const char *value, size_t valuelen)
{
    /* nghttp2 copies both (and writes the name in lower case). */
    nv->name = (uint8_t *)name;
    nv->namelen = namelen;
    nv->value = (uint8_t *)value;
    nv->valuelen = valuelen;
    nv->flags = NGHTTP2_NV_FLAG_NONE;
}

#define SET_HEADER(nv, name, value)  set_header(nv, name, strlen(name), value, strlen(value))

/* Add the caller's lines, "Name: value" each, ending in CR LF.
 * Returns how many, or -1. */
static int add_lines(nghttp2_nv *nva, const char *lines)
{
    int count = 0;
    const char *p = lines;
    while (*(p += strspn(p, "\r\n")) != '\0') {
        size_t len = strcspn(p, "\r\n");
        const char *colon = memchr(p, ':', len);
        if (colon == NULL || colon == p) {
            net_set_error("bad header line in the request (expected \"Name: value\")");
            return -1;
        }
        if (count == WS_H2_MAX_HEADERS) {
            net_set_error("too many request headers");
            return -1;
        }
        const char *value = colon + 1 + strspn(colon + 1, " \t");
        size_t value_len = (value < p + len) ? (size_t)(p + len - value) : 0;
        set_header(&nva[count++], p, (size_t)(colon - p), value, value_len);
        p += len;
    }
    return count;
}

/* Send the request for a WebSocket. Called with the lock held. */
static bool submit(stream_t *s, const char *path, const char *headers)
{
    ws_h2_t *h2 = s->h2;
    nghttp2_nv nva[6 + WS_H2_MAX_HEADERS];
    SET_HEADER(&nva[0], ":method", "CONNECT");
    SET_HEADER(&nva[1], ":protocol", "websocket");
    SET_HEADER(&nva[2], ":scheme", h2->tls ? "https" : "http");
    SET_HEADER(&nva[3], ":authority", h2->authority);
    SET_HEADER(&nva[4], ":path", path);
    SET_HEADER(&nva[5], "sec-websocket-version", "13");
    int extra = (headers != NULL) ? add_lines(&nva[6], headers) : 0;
    if (extra < 0) {
        return false;
    }

    uint32_t open = 0;
    for (const stream_t *other = h2->streams; other != NULL; other = other->next) {
        open += (other->id > 0 && !other->closed) ? 1 : 0;
    }
    uint32_t limit = nghttp2_session_get_remote_settings(h2->session, NGHTTP2_SETTINGS_MAX_CONCURRENT_STREAMS);
    if (h2->down) {
        net_set_errorf("%s", h2->reason);
        return false;
    }
    if (h2->goaway) {
        net_set_error("the server takes no new WebSockets on this connection");
        return false;
    }
    if (open >= limit) {    /* nghttp2 would hold the request back until another stream ends */
        net_set_errorf("the server allows no more than %u WebSockets on this connection", (unsigned)limit);
        return false;
    }

    const nghttp2_data_provider2 provider = { .read_callback = read_tx };
    int32_t id = nghttp2_submit_request2(h2->session, NULL, nva, 6 + (size_t)extra, &provider, s);
    if (id < 0) {
        net_set_errorf("the request could not be made (nghttp2: %s)", nghttp2_strerror(id));
        return false;
    }
    s->id = id;
    return true;
}

ws_t *ws_h2_connect(ws_h2_t *h2, const char *path, const char *headers)
{
    if (h2 == NULL || path == NULL || path[0] != '/') {
        net_set_error("bad argument");
        return NULL;
    }
    stream_t *s = calloc(1, sizeof(*s));
    osal_queue_t event = osal_queue_create(1, 1);
    if (s == NULL || event == NULL) {
        net_set_error("out of memory");
        osal_queue_delete(event);
        free(s);
        return NULL;
    }
    s->h2 = h2;
    s->event = event;
    s->wake = event;

    uint64_t deadline = osal_time_ms() + h2->timeout_ms;
    lock(h2);
    s->next = h2->streams;
    h2->streams = s;
    bool ok = submit(s, path, headers);
    if (ok) {
        flush(h2);
        while (s->status == 0 && !is_over(s) && wait_progress(s, deadline)) {
        }
        ok = is_accepted(s);
        if (s->status != 0 && !ok) {
            net_set_errorf("the server refused the WebSocket (status %d)", s->status);
        } else if (!ok && is_over(s)) {
            explain_end(s);
        } else if (!ok) {
            net_set_error("timed out");
        }
    }
    hand_over(h2);
    unlock(h2);

    ws_t *ws = NULL;
    if (ok) {
        const ws_io_t io = { stream_recv, stream_send, stream_close, s };
        ws = ws_attach(&io, true, h2->timeout_ms);
    }
    if (ws != NULL) {
        lock(h2);
        s->ws = ws;
        unlock(h2);
    } else {
        /* Closing must not replace the reason of the failure. */
        char reason[96];
        snprintf(reason, sizeof(reason), "%s", net_last_error());
        stream_close(s);
        net_set_errorf("%s", reason);
    }
    return ws;
}

/* ---- The receiving task ------------------------------------------------- */

/* Take in what has arrived. If that is nothing, wait for something to do,
 * up to timeout_ms. False once the connection has ended or is being closed. */
static bool serve(ws_h2_t *h2, uint32_t timeout_ms)
{
    lock(h2);
    if (h2->stopping || h2->down) {
        unlock(h2);
        return false;
    }
    if (!receive(h2) && !h2->down) {
        wait_network(h2, NET_READABLE | (h2->out_left > 0 ? NET_WRITABLE : 0), timeout_ms);
    }
    unlock(h2);
    return true;
}

static void receiving_task(void *arg)
{
    ws_h2_t *h2 = arg;
    while (serve(h2, WAIT_SLICE_MS)) {
    }
    signal_queue(h2->task_done);
}

/* ---- Waiting for several WebSockets ------------------------------------- */

static stream_t *find_ws(const ws_h2_t *h2, const ws_t *ws)
{
    for (stream_t *s = h2->streams; s != NULL; s = s->next) {
        if (ws != NULL && s->ws == ws) {
            return s;
        }
    }
    return NULL;
}

/* Do any of these have something for ws_recv()? */
static bool any_ready(const ws_h2_t *h2, ws_t *const ws[], size_t count)
{
    bool any = h2->down;
    for (size_t i = 0; i < count && !any; i++) {
        const stream_t *s = find_ws(h2, ws[i]);
        any = s != NULL && (s->rx_len > 0 || is_over(s));
    }
    return any;
}

bool ws_h2_wait(ws_h2_t *h2, ws_t *const ws[], size_t count, uint32_t timeout_ms)
{
    if (h2 == NULL || (ws == NULL && count > 0)) {
        net_set_error("bad argument");
        return false;
    }
    uint64_t deadline = osal_time_ms() + timeout_ms;
    stream_t *first = NULL;

    lock(h2);
    /* Meanwhile all of them report to the queue of the first one. */
    for (size_t i = 0; i < count; i++) {
        stream_t *s = find_ws(h2, ws[i]);
        if (s != NULL) {
            first = (first != NULL) ? first : s;
            s->wake = first->event;
        }
    }
    bool in_time = true;
    while (!any_ready(h2, ws, count) && in_time) {
        if (first != NULL) {
            in_time = wait_change(first, deadline);
        } else {
            /* None of them is open here: only the connection can end. */
            uint32_t left = ms_left(deadline);
            unlock(h2);
            osal_sleep_ms(left < WAIT_SLICE_MS ? left : WAIT_SLICE_MS);
            lock(h2);
            in_time = left > 0;
        }
    }
    bool ready = any_ready(h2, ws, count);
    for (size_t i = 0; i < count; i++) {
        stream_t *s = find_ws(h2, ws[i]);
        if (s != NULL) {
            s->wake = s->event;
        }
    }
    unlock(h2);
    return ready;
}

bool ws_h2_is_open(ws_h2_t *h2)
{
    if (h2 == NULL) {
        return false;
    }
    lock(h2);
    /* Also false when the server has said goodbye and no stream is left,
     * though the last bytes for it may still be on their way. */
    bool open = !h2->down && nghttp2_session_want_read(h2->session);
    unlock(h2);
    return open;
}

/* ---- Opening and closing the connection --------------------------------- */

static void destroy(ws_h2_t *h2)
{
    nghttp2_session_del(h2->session);       /* NULL is fine, here and below */
    net_conn_close(h2->conn);
    osal_queue_delete(h2->task_done);
    for (int i = 0; i < LINE_PLACES; i++) {
        osal_queue_delete(h2->place[i]);
    }
    osal_mutex_delete(h2->guard);
    free(h2);
}

static int start_session(ws_h2_t *h2)
{
    nghttp2_session_callbacks *callbacks = NULL;
    nghttp2_option *option = NULL;
    int rv = nghttp2_session_callbacks_new(&callbacks);
    if (rv == 0) {
        rv = nghttp2_option_new(&option);
    }
    if (rv == 0) {
        nghttp2_session_callbacks_set_on_header_callback(callbacks, on_header);
        nghttp2_session_callbacks_set_on_frame_recv_callback(callbacks, on_frame_recv);
        nghttp2_session_callbacks_set_on_data_chunk_recv_callback(callbacks, on_data_chunk);
        nghttp2_session_callbacks_set_on_stream_close_callback(callbacks, on_stream_close);
        nghttp2_session_callbacks_set_error_callback2(callbacks, on_error);
        nghttp2_option_set_no_auto_window_update(option, 1);    /* stream_recv() says what was read */
        nghttp2_option_set_max_deflate_dynamic_table_size(option, SEND_TABLE_SIZE);
        rv = nghttp2_session_client_new3(&h2->session, callbacks, h2, option, NULL);
    }
    nghttp2_option_del(option);
    nghttp2_session_callbacks_del(callbacks);
    if (rv == 0) {
        const nghttp2_settings_entry settings[] = {
            { NGHTTP2_SETTINGS_ENABLE_PUSH, 0 },
            { NGHTTP2_SETTINGS_INITIAL_WINDOW_SIZE, WS_H2_RX_BUFFER },
            /* Means nothing from a client (RFC 8441 section 3), but HAProxy
             * 2.6.28, 2.8.23, 3.0.22, 3.2.18 and 3.3.9 refuse one that
             * does not send it. */
            { NGHTTP2_SETTINGS_ENABLE_CONNECT_PROTOCOL, 1 },
        };
        rv = nghttp2_submit_settings(h2->session, NGHTTP2_FLAG_NONE, settings,
                                     sizeof(settings) / sizeof(settings[0]));
    }
    return rv;
}

/* Connect and exchange settings. The receiving task does not run yet. */
static bool connect_now(ws_h2_t *h2, const http_url_t *u)
{
    /* Over TLS, HTTP/2 is agreed on in the handshake, under the name "h2". */
    h2->conn = u->tls ? net_conn_open_alpn(u->host, u->port, "h2", h2->timeout_ms)
                      : net_conn_open(u->host, u->port, false, h2->timeout_ms);
    if (h2->conn == NULL) {
        if (u->tls && strstr(net_last_error(), "does not speak h2") != NULL) {
            net_set_error("the server does not speak HTTP/2 on this port");     /* net_tls's words, made plain */
        }
        return false;
    }
    int rv = start_session(h2);
    if (rv != 0) {
        library_failed(h2, rv);
    }
    flush(h2);
    /* Wait for the server's settings, which say whether it carries
     * WebSockets, and for its word that ours are in force: from then on it
     * keeps to the size of our buffers. */
    uint64_t deadline = osal_time_ms() + h2->timeout_ms;
    while (!h2->down && !(h2->settings_seen && h2->settings_accepted)) {
        if (ms_left(deadline) == 0) {
            connection_down(h2, false, "timed out");
        } else {
            serve(h2, ms_left(deadline));
        }
    }
    if (h2->down) {
        net_set_errorf("%s", h2->down_by_server ? "the server closed the connection instead of starting HTTP/2"
                                                : h2->reason);
        return false;
    }
    if (nghttp2_session_get_remote_settings(h2->session, NGHTTP2_SETTINGS_ENABLE_CONNECT_PROTOCOL) != 1) {
        net_set_error("the server does not offer WebSockets over HTTP/2");
        return false;
    }
    return true;
}

ws_h2_t *ws_h2_open(const char *url, uint32_t timeout_ms)
{
    http_url_t u;
    if (!http_parse_url(url, &u)) {
        return NULL;
    }
    ws_h2_t *h2 = calloc(1, sizeof(*h2));
    if (h2 == NULL) {
        net_set_error("out of memory");
        return NULL;
    }
    h2->timeout_ms = (timeout_ms != 0) ? timeout_ms : HTTP_DEFAULT_TIMEOUT_MS;
    h2->tls = u.tls;
    if (u.default_port) {
        snprintf(h2->authority, sizeof(h2->authority), "%s", u.host);
    } else {
        snprintf(h2->authority, sizeof(h2->authority), "%s:%u", u.host, (unsigned)u.port);
    }
    h2->guard = osal_mutex_create();
    h2->task_done = osal_queue_create(1, 1);
    bool ok = h2->guard != NULL && h2->task_done != NULL;
    for (int i = 0; i < LINE_PLACES; i++) {
        h2->place[i] = osal_queue_create(1, 1);
        ok = ok && h2->place[i] != NULL;
    }
    if (!ok) {
        net_set_error("out of memory");
    }
    ok = ok && connect_now(h2, &u);
    if (ok && osal_task_create("ws_h2", receiving_task, h2, TASK_STACK, TASK_PRIORITY, OSAL_CORE_ANY) == NULL) {
        net_set_error("out of memory");
        ok = false;
    }
    if (!ok) {
        destroy(h2);
        return NULL;
    }
    return h2;
}

bool ws_h2_close(ws_h2_t *h2)
{
    if (h2 == NULL) {
        return true;
    }
    lock(h2);
    if (h2->streams != NULL) {
        unlock(h2);
        net_set_error("close the WebSockets on this connection first");
        return false;
    }
    h2->stopping = true;
    if (!h2->down && nghttp2_session_terminate_session(h2->session, NGHTTP2_NO_ERROR) == 0) {
        flush(h2);      /* a goodbye; best effort */
    }
    unlock(h2);
    /* The task waits for nothing longer than WAIT_SLICE_MS. */
    uint8_t one;
    osal_queue_recv(h2->task_done, &one, OSAL_WAIT_FOREVER);
    destroy(h2);
    return true;
}

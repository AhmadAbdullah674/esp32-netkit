/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/* net_http2: HTTP/2 client over net_conn (plain TCP or TLS).
 *
 * nghttp2 does the HTTP/2 work in memory: it turns requests into bytes to
 * send and bytes received into callbacks. This file moves those bytes over
 * the connection and turns the callbacks into the blocking calls of
 * net_http2.h. One request is in progress at a time. */

#include "net_http2.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include <nghttp2/nghttp2.h>

#include "net_conn.h"
#include "net_socket.h"

#define RX_SIZE          2048   /* bytes taken from the network per read */
#define TX_SIZE          512    /* small frames are gathered up to this size before sending */
#define SEND_TABLE_SIZE  512    /* header compression: memory for request headers already sent */
#define USER_AGENT       "esp32-netkit"

struct http2_client {
    net_conn_t *conn;
    nghttp2_session *session;
    char host[HTTP_HOST_MAX];
    uint16_t port;
    bool tls;
    bool default_port;
    uint32_t timeout_ms;

    /* The connection. */
    bool settings_seen;         /* the server's first settings arrived: it speaks HTTP/2 */
    bool not_http2;             /* what arrived instead was not HTTP/2 */
    bool goaway;                /* the server takes no new requests on this connection */
    uint32_t goaway_code;
    bool over;                  /* nghttp2 is done with this connection */
    bool peer_closed;

    /* The request in progress. */
    int32_t stream_id;          /* 0: none */
    bool headers_done;          /* status and headers of the reply are complete */
    bool in_trailers;           /* the header block arriving now is the trailers */
    bool reply_done;            /* the server has sent all of its reply */
    bool stream_closed;         /* nghttp2 has closed the stream */
    uint32_t stream_error;      /* its error code then; 0 for a normal end */
    int status;
    long content_length;
    const uint8_t *body;        /* request body: the part not handed to nghttp2 yet */
    size_t body_left;
    bool body_stopped;          /* the reply began first; the rest of the body is not sent */

    /* The reply body: nghttp2 hands out pieces of rx. data is the piece the
     * caller has not read yet. nghttp2 stops (paused) at each piece, and
     * must be called again afterwards, also when rx has no more bytes. */
    const uint8_t *data;
    size_t data_len;
    bool paused;
    size_t rx_len;              /* bytes in rx */
    size_t rx_pos;              /* of which nghttp2 has taken this many */

    /* Reply headers and trailers, stored as name 0 value 0 name 0 value 0 ... */
    size_t head_len;
    size_t trail_len;
    char head[HTTP2_HEADER_SIZE];
    char trail[HTTP2_TRAILER_SIZE];

    uint8_t rx[RX_SIZE];
    uint8_t tx[TX_SIZE];
};

/* ---- Reply headers and trailers ---------------------------------------- */

static void store_field(char *buf, size_t cap, size_t *len,
                        const uint8_t *name, size_t namelen, const uint8_t *value, size_t valuelen)
{
    if (namelen + valuelen + 2 > cap - *len) {
        return;     /* does not fit: dropped */
    }
    char *p = buf + *len;
    memcpy(p, name, namelen);
    p[namelen] = '\0';
    memcpy(p + namelen + 1, value, valuelen);
    p[namelen + 1 + valuelen] = '\0';
    *len += namelen + valuelen + 2;
}

static bool find_field(const char *buf, size_t len, const char *name, char *value, size_t cap)
{
    if (name == NULL || value == NULL || cap == 0) {
        return false;
    }
    size_t pos = 0;
    while (pos < len) {
        const char *field = buf + pos;
        const char *v = field + strlen(field) + 1;
        size_t vlen = strlen(v);
        if (strcasecmp(field, name) == 0) {
            if (vlen >= cap) {
                return false;
            }
            memcpy(value, v, vlen + 1);
            return true;
        }
        pos = (size_t)(v - buf) + vlen + 1;
    }
    return false;
}

/* A number made of digits only (nghttp2 has checked that). */
static long parse_number(const uint8_t *text, size_t len)
{
    long n = 0;
    for (size_t i = 0; i < len; i++) {
        if (n > (LONG_MAX - 9) / 10) {
            return -1;      /* too large for a long: treated as not given */
        }
        n = n * 10 + (text[i] - '0');
    }
    return n;
}

/* ---- What nghttp2 tells us (callbacks) ---------------------------------- */

static bool is_reply_headers(const http2_client_t *c, const nghttp2_frame *frame)
{
    return frame->hd.type == NGHTTP2_HEADERS && c->stream_id != 0 && frame->hd.stream_id == c->stream_id;
}

static int on_begin_headers(nghttp2_session *session, const nghttp2_frame *frame, void *user_data)
{
    http2_client_t *c = user_data;
    (void)session;
    if (is_reply_headers(c, frame)) {
        if (c->headers_done) {
            c->in_trailers = true;
            c->trail_len = 0;
        } else {
            /* The reply's headers, or again after an interim reply (status 1xx). */
            c->head_len = 0;
            c->status = 0;
            c->content_length = -1;
        }
    }
    return 0;
}

static int on_header(nghttp2_session *session, const nghttp2_frame *frame,
                     const uint8_t *name, size_t namelen, const uint8_t *value, size_t valuelen,
                     uint8_t flags, void *user_data)
{
    http2_client_t *c = user_data;
    (void)session;
    (void)flags;
    if (!is_reply_headers(c, frame)) {
        return 0;
    }
    if (c->in_trailers) {
        store_field(c->trail, sizeof(c->trail), &c->trail_len, name, namelen, value, valuelen);
    } else if (namelen == 7 && memcmp(name, ":status", 7) == 0) {
        c->status = (int)parse_number(value, valuelen);
    } else {
        if (namelen == 14 && memcmp(name, "content-length", 14) == 0) {
            c->content_length = parse_number(value, valuelen);
        }
        store_field(c->head, sizeof(c->head), &c->head_len, name, namelen, value, valuelen);
    }
    return 0;
}

static int on_frame_recv(nghttp2_session *session, const nghttp2_frame *frame, void *user_data)
{
    http2_client_t *c = user_data;
    (void)session;
    switch (frame->hd.type) {
    case NGHTTP2_SETTINGS:
        if ((frame->hd.flags & NGHTTP2_FLAG_ACK) == 0) {
            c->settings_seen = true;
        }
        break;
    case NGHTTP2_GOAWAY:
        c->goaway = true;
        c->goaway_code = frame->goaway.error_code;
        break;
    case NGHTTP2_HEADERS:
    case NGHTTP2_DATA:
        if (c->stream_id == 0 || frame->hd.stream_id != c->stream_id) {
            break;
        }
        /* A header block with status 1xx is an interim reply; the real one follows. */
        if (frame->hd.type == NGHTTP2_HEADERS && !c->headers_done && c->status >= 200) {
            c->headers_done = true;
        }
        if (frame->hd.flags & NGHTTP2_FLAG_END_STREAM) {
            c->reply_done = true;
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
    http2_client_t *c = user_data;
    (void)session;
    (void)flags;
    if (c->stream_id == 0 || stream_id != c->stream_id || len == 0) {
        return 0;       /* of a request that was given up: thrown away */
    }
    /* Stop here until the caller has read this piece: it lies in rx. */
    c->data = data;
    c->data_len = len;
    c->paused = true;
    return NGHTTP2_ERR_PAUSE;
}

static int on_stream_close(nghttp2_session *session, int32_t stream_id, uint32_t error_code, void *user_data)
{
    http2_client_t *c = user_data;
    (void)session;
    if (c->stream_id != 0 && stream_id == c->stream_id) {
        c->stream_closed = true;
        c->stream_error = error_code;
    }
    return 0;
}

static int on_error(nghttp2_session *session, int lib_error_code, const char *msg, size_t len, void *user_data)
{
    http2_client_t *c = user_data;
    (void)session;
    (void)msg;
    (void)len;
    if (lib_error_code == NGHTTP2_ERR_SETTINGS_EXPECTED) {
        c->not_http2 = true;
    }
    return 0;
}

/* nghttp2 asks for the next part of the request body. */
static nghttp2_ssize read_body(nghttp2_session *session, int32_t stream_id, uint8_t *buf, size_t length,
                               uint32_t *data_flags, nghttp2_data_source *source, void *user_data)
{
    http2_client_t *c = user_data;
    (void)session;
    (void)source;
    if (c->stream_id == 0 || stream_id != c->stream_id || c->body_stopped) {
        return NGHTTP2_ERR_DEFERRED;    /* never continued: the stream is reset instead */
    }
    size_t n = (c->body_left < length) ? c->body_left : length;
    memcpy(buf, c->body, n);
    c->body += n;
    c->body_left -= n;
    if (c->body_left == 0) {
        *data_flags |= NGHTTP2_DATA_FLAG_EOF;
    }
    return (nghttp2_ssize)n;
}

/* ---- Moving bytes ------------------------------------------------------- */

static void drop(http2_client_t *c)
{
    nghttp2_session_del(c->session);    /* NULL is fine */
    net_conn_close(c->conn);
    c->session = NULL;
    c->conn = NULL;
    c->stream_id = 0;
    c->data_len = 0;
    c->paused = false;
    c->rx_len = c->rx_pos = 0;
}

static void library_failed(http2_client_t *c, int rv)
{
    drop(c);
    if (rv == NGHTTP2_ERR_NOMEM) {
        net_set_error("out of memory");
    } else {
        net_set_errorf("HTTP/2 failed (nghttp2 error %d)", rv);
    }
}

/* Send everything nghttp2 has ready. It hands out one frame at a time;
 * small ones are gathered in tx, so that a request does not travel as
 * several tiny packets (and TLS records). */
static bool flush(http2_client_t *c)
{
    size_t used = 0;
    for (;;) {
        const uint8_t *chunk;
        nghttp2_ssize n = nghttp2_session_mem_send2(c->session, &chunk);
        if (n < 0) {
            library_failed(c, (int)n);
            return false;
        }
        if (n == 0) {
            break;
        }
        size_t len = (size_t)n;
        bool ok = true;
        if (len > sizeof(c->tx) - used) {
            /* No room behind what is gathered: that goes first. */
            ok = used == 0 || net_conn_send(c->conn, c->tx, used, c->timeout_ms);
            used = 0;
            if (ok && len >= sizeof(c->tx)) {
                ok = net_conn_send(c->conn, chunk, len, c->timeout_ms);
                len = 0;
            }
        }
        if (!ok) {
            drop(c);    /* part of a frame may be out: the connection is of no use now */
            return false;
        }
        memcpy(c->tx + used, chunk, len);
        used += len;
    }
    if (used > 0 && !net_conn_send(c->conn, c->tx, used, c->timeout_ms)) {
        drop(c);
        return false;
    }
    return true;
}

/* Give nghttp2 the bytes in rx it has not seen yet (it calls the callbacks
 * above), then send what it wants to answer: acknowledgements, pings,
 * permission for the server to send more. */
static bool feed(http2_client_t *c)
{
    c->paused = false;
    nghttp2_ssize used = nghttp2_session_mem_recv2(c->session, c->rx + c->rx_pos, c->rx_len - c->rx_pos);
    if (used < 0) {
        library_failed(c, (int)used);
        return false;
    }
    c->rx_pos += (size_t)used;
    if (c->not_http2) {
        c->over = true;     /* whatever answered would not understand a goodbye */
        return true;
    }
    if (!flush(c)) {
        return false;
    }
    if (!nghttp2_session_want_read(c->session) && !nghttp2_session_want_write(c->session)) {
        c->over = true;
    }
    return true;
}

/* One step of receiving: continue with what is in rx, or else wait for
 * more from the network. False after a timeout (the connection stays) or
 * a failure (the connection is dropped). */
static bool pump(http2_client_t *c)
{
    if (!c->paused && c->rx_pos == c->rx_len) {
        int n = net_conn_recv(c->conn, c->rx, sizeof(c->rx), c->timeout_ms);
        if (n == NET_TIMEOUT) {
            return false;
        }
        if (n <= 0) {
            c->peer_closed = (n == NET_CLOSED);
            drop(c);
            if (c->peer_closed) {
                net_set_error("the server closed the connection");
            }
            return false;
        }
        c->rx_len = (size_t)n;
        c->rx_pos = 0;
    }
    return feed(c);
}

/* nghttp2 ended the connection: say why and drop it. */
static void connection_over(http2_client_t *c)
{
    drop(c);
    if (c->not_http2) {
        net_set_error("the server does not speak HTTP/2 on this port");
    } else if (c->goaway) {
        net_set_errorf("the server closed the HTTP/2 connection (%s)", nghttp2_http2_strerror(c->goaway_code));
    } else {
        net_set_error("the HTTP/2 connection ended after a protocol error");
    }
}

/* Stop the request in progress, if any: the server is told to forget it. */
static void give_up(http2_client_t *c)
{
    bool open = c->session != NULL && c->stream_id != 0 && !c->stream_closed;
    int32_t id = c->stream_id;
    c->stream_id = 0;
    c->data_len = 0;
    if (open && nghttp2_submit_rst_stream(c->session, NGHTTP2_FLAG_NONE, id, NGHTTP2_CANCEL) == 0) {
        flush(c);
    }
}

/* ---- Connecting --------------------------------------------------------- */

static bool connect_now(http2_client_t *c)
{
    c->settings_seen = c->not_http2 = c->goaway = c->over = c->peer_closed = false;
    /* Over TLS, HTTP/2 is agreed on in the handshake, under the name "h2". */
    c->conn = c->tls ? net_conn_open_alpn(c->host, c->port, "h2", c->timeout_ms)
                     : net_conn_open(c->host, c->port, false, c->timeout_ms);
    if (c->conn == NULL) {
        if (c->tls && strstr(net_last_error(), "does not speak h2") != NULL) {
            net_set_error("the server does not speak HTTP/2 on this port");     /* net_tls's words, made plain */
        }
        return false;
    }

    nghttp2_session_callbacks *callbacks = NULL;
    nghttp2_option *option = NULL;
    int rv = nghttp2_session_callbacks_new(&callbacks);
    if (rv == 0) {
        rv = nghttp2_option_new(&option);
    }
    if (rv == 0) {
        nghttp2_session_callbacks_set_on_begin_headers_callback(callbacks, on_begin_headers);
        nghttp2_session_callbacks_set_on_header_callback(callbacks, on_header);
        nghttp2_session_callbacks_set_on_frame_recv_callback(callbacks, on_frame_recv);
        nghttp2_session_callbacks_set_on_data_chunk_recv_callback(callbacks, on_data_chunk);
        nghttp2_session_callbacks_set_on_stream_close_callback(callbacks, on_stream_close);
        nghttp2_session_callbacks_set_error_callback2(callbacks, on_error);
        nghttp2_option_set_max_deflate_dynamic_table_size(option, SEND_TABLE_SIZE);
        rv = nghttp2_session_client_new3(&c->session, callbacks, c, option, NULL);
    }
    nghttp2_option_del(option);
    nghttp2_session_callbacks_del(callbacks);
    if (rv == 0) {
        /* Our settings: the server must not start requests of its own ("push"). */
        const nghttp2_settings_entry settings[] = { { NGHTTP2_SETTINGS_ENABLE_PUSH, 0 } };
        rv = nghttp2_submit_settings(c->session, NGHTTP2_FLAG_NONE, settings, 1);
    }
    if (rv != 0) {
        library_failed(c, rv);
        return false;
    }

    /* Both sides start with their settings. Wait for the server's, so that
     * a server that does not speak HTTP/2 is noticed here. */
    if (!flush(c)) {
        return false;
    }
    while (!c->settings_seen) {
        if (c->over) {
            connection_over(c);
            return false;
        }
        if (!pump(c)) {
            if (c->peer_closed) {
                net_set_error("the server closed the connection instead of starting HTTP/2");
            }
            drop(c);
            return false;
        }
    }
    return true;
}

/* Before a new request: end the previous one, look at what the server sent
 * while the connection was idle (without waiting), and connect again if the
 * connection is gone or about to go. */
static bool prepare(http2_client_t *c)
{
    give_up(c);
    while (c->conn != NULL && !c->over) {
        if (!c->paused && c->rx_pos == c->rx_len) {
            int n = net_conn_recv(c->conn, c->rx, sizeof(c->rx), 0);
            if (n == NET_TIMEOUT) {
                break;      /* nothing waiting */
            }
            if (n <= 0) {
                drop(c);
                break;
            }
            c->rx_len = (size_t)n;
            c->rx_pos = 0;
        }
        feed(c);            /* drops the connection itself if it fails */
    }
    if (c->conn != NULL && (c->over || c->goaway)) {
        drop(c);
    }

    c->headers_done = c->in_trailers = c->reply_done = c->stream_closed = c->body_stopped = false;
    c->stream_error = 0;
    c->status = 0;
    c->content_length = -1;
    c->head_len = c->trail_len = 0;
    c->body = NULL;
    c->body_left = 0;
    return c->conn != NULL || connect_now(c);
}

/* ---- Requests ----------------------------------------------------------- */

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

/* The four headers every request starts with. authority is scratch space
 * for "host:port". Returns how many were set. */
static size_t set_request_line(const http2_client_t *c, nghttp2_nv *nva, char *authority, size_t cap,
                               const char *method, const char *path, size_t path_len)
{
    if (c->default_port) {
        snprintf(authority, cap, "%s", c->host);
    } else {
        snprintf(authority, cap, "%s:%u", c->host, (unsigned)c->port);
    }
    SET_HEADER(&nva[0], ":method", method);
    SET_HEADER(&nva[1], ":scheme", c->tls ? "https" : "http");
    SET_HEADER(&nva[2], ":authority", authority);
    set_header(&nva[3], ":path", 5, path, path_len);
    return 4;
}

/* Hand the request to nghttp2. Returns the stream number, or -1. */
static int32_t submit(http2_client_t *c, const nghttp2_nv *nva, size_t count, const void *body, size_t body_len)
{
    const nghttp2_data_provider2 provider = { .read_callback = read_body };
    c->body = body;
    c->body_left = body_len;
    int32_t id = nghttp2_submit_request2(c->session, NULL, nva, count, body_len > 0 ? &provider : NULL, NULL);
    if (id < 0) {
        library_failed(c, id);
        return -1;
    }
    return id;
}

/* Header lines HTTP/2 does not allow (they describe an HTTP/1.1
 * connection), and Host, which is the ":authority" above. */
static bool is_left_out(const char *name, size_t len)
{
    static const char *const names[] = {
        "connection", "keep-alive", "proxy-connection", "transfer-encoding", "upgrade", "host",
    };
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        if (strlen(names[i]) == len && strncasecmp(name, names[i], len) == 0) {
            return true;
        }
    }
    return false;
}

/* The header arrays are large for a small stack, so the two functions that
 * build them are not merged into their callers: their stack is free again
 * before the network is used. */

__attribute__((noinline))
static int32_t submit_request(http2_client_t *c, const http_request_t *req, const char *method,
                              const char *path, size_t path_len)
{
    nghttp2_nv nva[4 + 3 + HTTP2_MAX_REQUEST_HEADERS];
    char authority[HTTP_HOST_MAX + 8];
    char length_text[12];
    size_t n = set_request_line(c, nva, authority, sizeof(authority), method, path, path_len);

    bool sends_length = req->body_len > 0 || strcmp(method, "POST") == 0 ||
                        strcmp(method, "PUT") == 0 || strcmp(method, "PATCH") == 0;
    if (sends_length) {
        snprintf(length_text, sizeof(length_text), "%u", (unsigned)req->body_len);
        SET_HEADER(&nva[n++], "content-length", length_text);
    }
    if (req->body_len > 0) {
        SET_HEADER(&nva[n++], "content-type",
                   req->content_type != NULL ? req->content_type : "application/octet-stream");
    }

    /* The caller's lines: "Name: value", each ending in CR LF. */
    bool own_user_agent = false;
    size_t lines = 0;
    const char *p = (req->headers != NULL) ? req->headers : "";
    while (*p != '\0') {
        size_t line_len = strcspn(p, "\r\n");
        const char *end = p + line_len;
        const char *colon = memchr(p, ':', line_len);
        if (line_len > 0 && (colon == NULL || colon == p)) {
            net_set_error("bad header line in the request (expected \"Name: value\")");
            return -1;
        }
        if (line_len > 0 && !is_left_out(p, (size_t)(colon - p))) {
            const char *value = colon + 1;
            while (value < end && (*value == ' ' || *value == '\t')) {
                value++;
            }
            while (end > value && (end[-1] == ' ' || end[-1] == '\t')) {
                end--;
            }
            if (lines == HTTP2_MAX_REQUEST_HEADERS) {
                net_set_error("too many request headers");
                return -1;
            }
            lines++;
            own_user_agent = own_user_agent ||
                             ((size_t)(colon - p) == 10 && strncasecmp(p, "user-agent", 10) == 0);
            set_header(&nva[n++], p, (size_t)(colon - p), value, (size_t)(end - value));
        }
        p += line_len;
        p += strspn(p, "\r\n");
    }
    if (!own_user_agent) {
        SET_HEADER(&nva[n++], "user-agent", USER_AGENT);
    }
    return submit(c, nva, n, req->body, req->body_len);
}

__attribute__((noinline))
static int32_t submit_exchange(http2_client_t *c, const char *method, const char *path,
                               const http2_header_t *headers, size_t header_count,
                               const void *body, size_t body_len)
{
    nghttp2_nv nva[4 + HTTP2_MAX_REQUEST_HEADERS];
    char authority[HTTP_HOST_MAX + 8];
    size_t n = set_request_line(c, nva, authority, sizeof(authority), method, path, strlen(path));
    for (size_t i = 0; i < header_count; i++) {
        SET_HEADER(&nva[n++], headers[i].name, headers[i].value);
    }
    return submit(c, nva, n, body, body_len);
}

/* The request is with nghttp2: send it and read until the reply's status
 * and headers are in. */
static bool await_reply(http2_client_t *c, int32_t id, http_response_t *resp)
{
    if (id < 0) {
        return false;
    }
    c->stream_id = id;
    for (;;) {
        if (!flush(c)) {
            return false;
        }
        /* Done when the headers are in and the body is out. If the reply's
         * body begins (or the whole reply ends) before that, the server did
         * not wait for the rest of the request: it is not sent. */
        if (c->headers_done && (c->body_left == 0 || c->reply_done || c->data_len > 0)) {
            break;
        }
        if (c->stream_closed) {
            c->stream_id = 0;
            net_set_errorf("the HTTP/2 stream was reset (%s)", nghttp2_http2_strerror(c->stream_error));
            return false;
        }
        if (c->over) {
            connection_over(c);
            return false;
        }
        if (!pump(c)) {
            give_up(c);
            return false;
        }
    }
    c->body_stopped = c->body_left > 0;
    if (resp != NULL) {
        resp->status = c->status;
        resp->content_length = c->content_length;
    }
    return true;
}

bool http2_client_request(http2_client_t *c, const http_request_t *req, http_response_t *resp)
{
    if (c == NULL || req == NULL || req->url == NULL) {
        net_set_error("bad argument");
        return false;
    }
    if (req->body == NULL && req->body_len > 0) {
        net_set_error("body_len is set but body is NULL (HTTP/2 requests are sent in one piece)");
        return false;
    }

    /* The path: req->url is either a full URL or already a path. */
    const char *path = req->url;
    size_t path_len = strcspn(path, "#");
    if (path[0] != '/') {
        http_url_t u;
        if (!http_parse_url(req->url, &u)) {
            return false;
        }
        path = u.path;
        path_len = u.path_len;
        /* A full URL may name another server than the one this client was
         * opened for: the request goes there, on a new connection. */
        if (u.port != c->port || u.tls != c->tls || strcasecmp(u.host, c->host) != 0) {
            give_up(c);
            drop(c);
            memcpy(c->host, u.host, sizeof(c->host));
            c->port = u.port;
            c->tls = u.tls;
            c->default_port = u.default_port;
        }
    }
    const char *method = req->method;
    if (method == NULL) {
        method = (req->body_len > 0) ? "POST" : "GET";
    }
    return prepare(c) && await_reply(c, submit_request(c, req, method, path, path_len), resp);
}

bool http2_client_exchange(http2_client_t *c, const char *method, const char *path,
                           const http2_header_t *headers, size_t header_count,
                           const void *body, size_t body_len, http_response_t *resp)
{
    if (c == NULL || method == NULL || path == NULL || path[0] != '/' ||
        (headers == NULL && header_count > 0) || (body == NULL && body_len > 0)) {
        net_set_error("bad argument");
        return false;
    }
    if (header_count > HTTP2_MAX_REQUEST_HEADERS) {
        net_set_error("too many request headers");
        return false;
    }
    return prepare(c) &&
           await_reply(c, submit_exchange(c, method, path, headers, header_count, body, body_len), resp);
}

int http2_client_read(http2_client_t *c, void *buf, size_t cap)
{
    if (c == NULL || buf == NULL || cap == 0) {
        net_set_error("bad argument");
        return HTTP2_ERROR;
    }
    for (;;) {
        if (c->stream_id == 0) {
            return 0;       /* no reply is being read */
        }
        if (c->data_len > 0) {
            size_t n = (c->data_len < cap) ? c->data_len : cap;
            memcpy(buf, c->data, n);
            c->data += n;
            c->data_len -= n;
            return (int)n;
        }
        if (c->reply_done) {
            give_up(c);     /* closes our side too, if the request body was cut short */
            return 0;
        }
        if (c->stream_closed) {
            c->stream_id = 0;
            net_set_errorf("the HTTP/2 stream was reset (%s)", nghttp2_http2_strerror(c->stream_error));
            return HTTP2_ERROR;
        }
        if (c->over) {
            connection_over(c);
            return HTTP2_ERROR;
        }
        if (!pump(c)) {
            bool cut = c->body_stopped && c->conn != NULL;
            give_up(c);
            if (cut) {
                net_set_error("the server began its reply before the request body was sent, "
                              "and did not finish it");
            }
            return HTTP2_ERROR;
        }
    }
}

int http2_client_read_all(http2_client_t *c, void *buf, size_t cap)
{
    if (c == NULL || buf == NULL || cap == 0) {
        net_set_error("bad argument");
        return HTTP2_ERROR;
    }
    char *out = buf;
    size_t total = 0;
    for (;;) {
        char extra;
        bool full = total == cap - 1;
        /* When full: fine only if the body ends exactly here. */
        int n = full ? http2_client_read(c, &extra, 1) : http2_client_read(c, out + total, cap - 1 - total);
        if (n < 0) {
            return HTTP2_ERROR;
        }
        if (n == 0) {
            break;
        }
        if (full) {
            give_up(c);
            net_set_error("response body larger than the buffer");
            return HTTP2_ERROR;
        }
        total += (size_t)n;
    }
    out[total] = '\0';
    return (int)total;
}

bool http2_client_header(http2_client_t *c, const char *name, char *value, size_t cap)
{
    return c != NULL && find_field(c->head, c->head_len, name, value, cap);
}

bool http2_client_trailer(http2_client_t *c, const char *name, char *value, size_t cap)
{
    return c != NULL && find_field(c->trail, c->trail_len, name, value, cap);
}

/* ---- Opening and closing ------------------------------------------------ */

http2_client_t *http2_client_open(const char *url, uint32_t timeout_ms)
{
    http_url_t u;
    if (!http_parse_url(url, &u)) {
        return NULL;
    }
    http2_client_t *c = calloc(1, sizeof(*c));
    if (c == NULL) {
        net_set_error("out of memory");
        return NULL;
    }
    memcpy(c->host, u.host, sizeof(c->host));
    c->port = u.port;
    c->tls = u.tls;
    c->default_port = u.default_port;
    c->timeout_ms = timeout_ms;
    if (!connect_now(c)) {
        free(c);
        return NULL;
    }
    return c;
}

void http2_client_close(http2_client_t *c)
{
    if (c == NULL) {
        return;
    }
    give_up(c);
    if (c->session != NULL && nghttp2_session_terminate_session(c->session, NGHTTP2_NO_ERROR) == 0) {
        flush(c);       /* a goodbye; best effort */
    }
    drop(c);
    free(c);
}

/* ---- One call ----------------------------------------------------------- */

static int one_shot(const http_request_t *req, void *buf, size_t cap, http_response_t *resp)
{
    if (buf == NULL || cap == 0) {
        net_set_error("bad argument");
        return HTTP2_ERROR;
    }
    http2_client_t *c = http2_client_open(req->url, HTTP_DEFAULT_TIMEOUT_MS);
    if (c == NULL) {
        return HTTP2_ERROR;
    }
    int n = HTTP2_ERROR;
    if (http2_client_request(c, req, resp)) {
        n = http2_client_read_all(c, buf, cap);
    }
    /* Closing must not replace the reason of a failure. */
    char reason[96];
    snprintf(reason, sizeof(reason), "%s", net_last_error());
    http2_client_close(c);
    if (n < 0) {
        net_set_errorf("%s", reason);
    }
    return n;
}

int http2_get(const char *url, void *buf, size_t cap, http_response_t *resp)
{
    const http_request_t req = { .method = "GET", .url = url };
    return one_shot(&req, buf, cap, resp);
}

int http2_post(const char *url, const char *content_type, const void *body, size_t body_len,
               void *buf, size_t cap, http_response_t *resp)
{
    const http_request_t req = {
        .method = "POST", .url = url, .content_type = content_type, .body = body, .body_len = body_len,
    };
    return one_shot(&req, buf, cap, resp);
}

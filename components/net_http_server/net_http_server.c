/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/* net_http_server, this repo's own server: one listener task, one task per
 * connection. Built unless CONFIG_NET_HTTP_SERVER_IMPL_ESPRESSIF is set. */

#include "net_http_server.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "net_conn.h"
#include "net_http.h"
#include "net_http_server_priv.h"
#include "net_socket.h"
#include "osal.h"

#define LISTENER_STACK   3072
#define REPLY_HEAD_MAX   256    /* status line and headers of a reply */
#define SKIP_BODY_MAX    8192   /* an unread request body up to this size is read and dropped */
#define POLL_MS          250    /* how often waiting tasks look at the stop flag */

struct http_server {
    http_server_config_t cfg;
    net_sock_t listener;
    atomic_int active;                  /* connection tasks alive */
    atomic_bool stopping;
    atomic_bool listener_done;
    atomic_uint stack_free;
};

typedef enum { REPLY_NONE, REPLY_BODY, REPLY_DONE } reply_state_t;

struct http_req {
    http_server_t *server;
    net_conn_t *conn;
    ws_t *ws;

    char *method;               /* these point into buf */
    char *path;
    char *query;
    bool http_1_0;
    bool head_only;             /* HEAD: reply without the body */
    bool keep_alive;
    bool expect_continue;       /* the client waits for "100 Continue" before sending its body */
    bool failed;                /* the connection is of no further use */
    size_t body_len;
    size_t body_left;           /* request body bytes not read yet */

    reply_state_t reply;
    bool reply_chunked;
    long reply_left;            /* body bytes still owed; -1 when no length was given */

    /* buf holds the request line and headers in [0, head_len), and in
     * [pos, len) whatever arrived after them in the same read. */
    size_t head_len;
    size_t len;
    size_t pos;
    char buf[HTTP_SERVER_BUFFER_SIZE];
};

typedef struct {
    http_server_t *server;
    net_sock_t sock;
} conn_start_t;

/* ---- Small helpers ----------------------------------------------------- */

static bool conn_send(http_req_t *r, const void *data, size_t len)
{
    if (r->failed || !net_conn_send(r->conn, data, len, r->server->cfg.timeout_ms)) {
        r->failed = true;
        return false;
    }
    return true;
}

/* Bytes after the request head: first what is already in buf, then the network. */
static int raw_read(http_req_t *r, void *dst, size_t cap, uint32_t timeout_ms)
{
    if (r->pos < r->len) {
        size_t n = r->len - r->pos;
        if (n > cap) {
            n = cap;
        }
        memcpy(dst, r->buf + r->pos, n);
        r->pos += n;
        return (int)n;
    }
    return net_conn_recv(r->conn, dst, cap, timeout_ms);
}

static void note_stack(http_server_t *s)
{
    unsigned now = (unsigned)osal_task_stack_free(NULL);
    unsigned seen = atomic_load(&s->stack_free);
    while (now < seen && !atomic_compare_exchange_weak(&s->stack_free, &seen, now)) {
    }
}

/* ---- The request ------------------------------------------------------- */

const char *http_req_method(const http_req_t *r) { return r->method; }
const char *http_req_path(const http_req_t *r)   { return r->path; }
const char *http_req_query(const http_req_t *r)  { return r->query; }
size_t http_req_body_length(const http_req_t *r) { return r->body_len; }
bool http_req_stopping(const http_req_t *r)      { return atomic_load(&r->server->stopping); }

bool http_req_header(const http_req_t *r, const char *name, char *value, size_t cap)
{
    return http_find_header(r->buf, r->head_len, name, value, cap);
}

bool http_req_param(const http_req_t *r, const char *name, char *value, size_t cap)
{
    return http_query_param(r->query, name, value, cap);
}

int http_req_read(http_req_t *r, void *buf, size_t cap)
{
    if (r->body_left == 0 || buf == NULL || cap == 0) {
        return 0;
    }
    if (r->expect_continue) {
        static const char go_on[] = "HTTP/1.1 100 Continue\r\n\r\n";
        if (r->reply != REPLY_NONE) {
            return -1;      /* an error reply went out; the client keeps its body */
        }
        r->expect_continue = false;
        if (!conn_send(r, go_on, sizeof(go_on) - 1)) {
            return -1;
        }
    }
    int n = r->failed ? -1 : raw_read(r, buf, cap < r->body_left ? cap : r->body_left,
                                      r->server->cfg.timeout_ms);
    if (n <= 0) {
        r->failed = true;
        return -1;
    }
    r->body_left -= (size_t)n;
    return n;
}

int http_req_read_all(http_req_t *r, void *buf, size_t cap)
{
    if (buf == NULL || cap == 0 || r->body_left > cap - 1) {
        net_set_error("request body larger than the buffer");
        return -1;
    }
    size_t total = 0;
    while (r->body_left > 0) {
        int n = http_req_read(r, (char *)buf + total, cap - 1 - total);
        if (n <= 0) {
            return -1;
        }
        total += (size_t)n;
    }
    ((char *)buf)[total] = '\0';
    return (int)total;
}

/* ---- The reply --------------------------------------------------------- */

/* Build the status line and headers in head. Returns the length, or 0 if they do not fit. */
static size_t build_head(http_req_t *r, char *head, size_t cap, int status, const char *content_type,
                         const char *headers, long content_length)
{
    bool no_body = status == 204 || status == 304;
    r->reply_chunked = false;
    r->reply_left = no_body ? 0 : content_length;
    if (content_length < 0 && !no_body) {
        if (r->http_1_0 || content_length == HTTP_LENGTH_UNTIL_CLOSE) {
            r->keep_alive = false;      /* the body ends where the connection ends */
        } else {
            r->reply_chunked = true;
        }
    }

    return http_format_head(head, cap, status, content_type, r->reply_chunked,
                            no_body ? -1 : content_length, !r->keep_alive, headers);
}

/* May a reply start now? A client that asked "Expect: 100-continue" is
 * still holding its body back: tell it to go on, unless the reply is an
 * error (then the body is never read and the connection closes). */
static bool reply_allowed(http_req_t *r, int status)
{
    if (r == NULL || r->reply != REPLY_NONE || r->ws != NULL) {
        net_set_error("a reply was already sent");
        return false;
    }
    if (r->expect_continue && status < 400) {
        static const char go_on[] = "HTTP/1.1 100 Continue\r\n\r\n";
        r->expect_continue = false;
        return conn_send(r, go_on, sizeof(go_on) - 1);
    }
    return true;
}

bool http_reply_begin(http_req_t *r, int status, const char *content_type,
                      const char *headers, long content_length)
{
    char head[REPLY_HEAD_MAX];
    if (!reply_allowed(r, status)) {
        return false;
    }
    size_t n = build_head(r, head, sizeof(head), status, content_type, headers, content_length);
    if (n == 0) {
        return false;
    }
    r->reply = REPLY_BODY;
    return conn_send(r, head, n);
}

bool http_reply(http_req_t *r, int status, const char *content_type, const void *body, size_t len)
{
    char head[REPLY_HEAD_MAX];
    if ((body == NULL && len > 0) || !reply_allowed(r, status)) {
        return false;
    }
    size_t n = build_head(r, head, sizeof(head), status, content_type, NULL, (long)len);
    if (n == 0) {
        return false;
    }
    r->reply = REPLY_DONE;
    if (r->head_only || r->reply_left == 0) {
        len = 0;
    }
    /* A short body goes out in the same packet as the headers. */
    if (len <= sizeof(head) - n) {
        if (len > 0) {
            memcpy(head + n, body, len);
        }
        return conn_send(r, head, n + len);
    }
    return conn_send(r, head, n) && conn_send(r, body, len);
}

bool http_reply_text(http_req_t *r, int status, const char *text)
{
    return http_reply(r, status, "text/plain", text, text != NULL ? strlen(text) : 0);
}

bool http_reply_write(http_req_t *r, const void *data, size_t len)
{
    if (r == NULL || r->reply != REPLY_BODY || (data == NULL && len > 0)) {
        net_set_error("call http_reply_begin first");
        return false;
    }
    if (r->head_only || len == 0) {
        return true;
    }
    if (r->reply_chunked) {
        /* Each piece travels as: its length in hex, CR LF, the data, CR LF. */
        char mark[12];
        int n = snprintf(mark, sizeof(mark), "%x\r\n", (unsigned)len);
        return conn_send(r, mark, (size_t)n) && conn_send(r, data, len) && conn_send(r, "\r\n", 2);
    }
    if (r->reply_left >= 0) {
        if ((long)len > r->reply_left) {
            net_set_error("more data than the content length given");
            return false;
        }
        r->reply_left -= (long)len;
    }
    return conn_send(r, data, len);
}

/* Called after the handler: complete whatever reply it began. */
static void reply_end(http_req_t *r)
{
    if (r->reply == REPLY_NONE) {
        http_reply_text(r, 500, "the handler sent no reply\n");
    } else if (r->reply == REPLY_BODY) {
        if (r->head_only) {
            /* only the headers were sent */
        } else if (r->reply_chunked) {
            conn_send(r, "0\r\n\r\n", 5);
        } else if (r->reply_left > 0) {
            r->failed = true;           /* shorter than promised: only closing can tell the client */
        }
    }
    r->reply = REPLY_DONE;
}

/* ---- WebSocket --------------------------------------------------------- */

static int ws_io_recv(void *ctx, void *buf, size_t cap, uint32_t timeout_ms)
{
    return raw_read(ctx, buf, cap, timeout_ms);
}

static bool ws_io_send(void *ctx, const void *data, size_t len, uint32_t timeout_ms)
{
    (void)timeout_ms;
    return conn_send(ctx, data, len);
}

ws_t *http_req_websocket(http_req_t *r)
{
    char key[32], upgrade[16], accept[WS_ACCEPT_LEN];
    if (!reply_allowed(r, 101)) {
        return NULL;
    }
    if (!http_req_header(r, "Upgrade", upgrade, sizeof(upgrade)) || strcasecmp(upgrade, "websocket") != 0 ||
        !http_req_header(r, "Sec-WebSocket-Key", key, sizeof(key)) || !ws_accept_key(key, accept)) {
        http_reply_text(r, 400, "this address expects a WebSocket connection\n");
        net_set_error("not a WebSocket request");
        return NULL;
    }
    char head[160];
    int n = snprintf(head, sizeof(head),
                     "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\n"
                     "Connection: Upgrade\r\nSec-WebSocket-Accept: %s\r\n\r\n", accept);
    r->reply = REPLY_DONE;
    r->keep_alive = false;
    if (!conn_send(r, head, (size_t)n)) {
        return NULL;
    }
    const ws_io_t io = { ws_io_recv, ws_io_send, NULL, r };
    r->ws = ws_attach(&io, false, r->server->cfg.timeout_ms);
    if (r->ws == NULL) {
        r->failed = true;
    }
    return r->ws;
}

/* ---- One connection ---------------------------------------------------- */

/* Read one request, call its handler, finish the reply.
 * Returns true if the connection can serve another request. */
static bool serve_one(http_req_t *r)
{
    http_server_t *s = r->server;

    /* Bytes that arrived after the previous request belong to this one. */
    r->len -= r->pos;
    memmove(r->buf, r->buf + r->pos, r->len);
    r->pos = 0;
    r->head_len = 0;
    r->reply = REPLY_NONE;
    r->body_len = r->body_left = 0;
    r->expect_continue = false;

    /* Read until the blank line that ends the headers. */
    char *end;
    uint32_t idle_ms = 0;
    while ((end = http_find_head_end(r->buf, r->len)) == NULL) {
        if (r->len == sizeof(r->buf)) {
            r->keep_alive = false;
            http_reply_text(r, 431, "request headers too large\n");
            return false;
        }
        int n = net_conn_recv(r->conn, r->buf + r->len, sizeof(r->buf) - r->len, POLL_MS);
        if (n == NET_TIMEOUT) {
            idle_ms += POLL_MS;
            if (idle_ms < s->cfg.timeout_ms && !atomic_load(&s->stopping)) {
                continue;
            }
        }
        if (n == NET_TIMEOUT && r->len > 0 && !atomic_load(&s->stopping)) {
            /* Part of a request came and the rest did not: say so. An
             * idle connection is closed without a word. */
            r->keep_alive = false;
            http_reply_text(r, 408, "the request did not arrive in time\n");
            return false;
        }
        if (n <= 0) {
            return false;       /* closed by the client, idle for too long, or failed */
        }
        r->len += (size_t)n;
    }
    r->head_len = (size_t)(end - r->buf) + 4;
    r->pos = r->head_len;

    /* "GET /path?query HTTP/1.1" */
    char *line_end = memchr(r->buf, '\r', r->head_len);
    char *sp1 = memchr(r->buf, ' ', (size_t)(line_end - r->buf));
    char *sp2 = (sp1 != NULL) ? memchr(sp1 + 1, ' ', (size_t)(line_end - sp1 - 1)) : NULL;
    r->keep_alive = false;
    if (sp2 == NULL || sp1 == r->buf || sp1[1] != '/' || line_end - sp2 != 9 ||
        memcmp(sp2 + 1, "HTTP/1.", 7) != 0) {
        http_reply_text(r, 400, "not an HTTP request\n");
        return false;
    }
    *sp1 = '\0';
    *sp2 = '\0';
    r->method = r->buf;
    r->path = sp1 + 1;
    r->query = sp2;             /* the empty string, unless there is a "?" */
    char *q = strchr(r->path, '?');
    if (q != NULL) {
        *q = '\0';
        r->query = q + 1;
    }
    r->http_1_0 = sp2[8] == '0';
    r->head_only = strcmp(r->method, "HEAD") == 0;

    char value[24];
    if (http_req_header(r, "Transfer-Encoding", value, sizeof(value))) {
        http_reply_text(r, 411, "send the body with a Content-Length\n");
        return false;
    }
    if (http_req_header(r, "Content-Length", value, sizeof(value))) {
        char *num_end;
        unsigned long length = strtoul(value, &num_end, 10);
        if (num_end == value || *num_end != '\0') {
            http_reply_text(r, 400, "bad Content-Length\n");
            return false;
        }
        r->body_len = r->body_left = (size_t)length;
    }
    r->keep_alive = !r->http_1_0 &&
                    !(http_req_header(r, "Connection", value, sizeof(value)) && strcasecmp(value, "close") == 0);
    r->expect_continue = r->body_left > 0 && http_req_header(r, "Expect", value, sizeof(value)) &&
                         strcasecmp(value, "100-continue") == 0;

    /* Find the handler. */
    const http_route_t *route = NULL;
    bool path_known = false;
    for (int i = 0; i < s->cfg.route_count && route == NULL; i++) {
        const http_route_t *candidate = &s->cfg.routes[i];
        if (http_path_matches(candidate->path, r->path)) {
            path_known = true;
            if (candidate->method == NULL || strcmp(candidate->method, r->method) == 0 ||
                (r->head_only && strcmp(candidate->method, "GET") == 0)) {
                route = candidate;
            }
        }
    }
    if (route != NULL) {
        route->handler(r, route->arg);
    } else if (path_known) {
        http_reply_text(r, 405, "this address does not take that method\n");
    } else {
        http_reply_text(r, 404, "nothing at this address\n");
    }

    if (r->ws != NULL) {
        ws_close(r->ws);
        r->ws = NULL;
        return false;
    }
    reply_end(r);

    /* Before the next request can be read, the rest of this one must be out of the way. */
    if (r->body_left > 0 && (r->expect_continue || r->body_left > SKIP_BODY_MAX)) {
        return false;
    }
    while (r->body_left > 0) {
        char skip[64];
        if (http_req_read(r, skip, sizeof(skip)) <= 0) {
            return false;
        }
    }
    return r->keep_alive && !r->failed;
}

static void connection_task(void *arg)
{
    conn_start_t start = *(conn_start_t *)arg;
    http_server_t *s = start.server;
    free(arg);

    http_req_t *r = calloc(1, sizeof(*r));
    if (r == NULL) {
        net_close(start.sock);
    } else {
        r->server = s;
        r->conn = net_conn_accept(start.sock, s->cfg.tls, s->cfg.timeout_ms);
        if (r->conn != NULL) {
            while (!atomic_load(&s->stopping) && serve_one(r)) {
            }
            net_conn_close(r->conn);
        }
        free(r);
    }
    note_stack(s);
    atomic_fetch_sub(&s->active, 1);
}

/* ---- The server -------------------------------------------------------- */

static void listener_task(void *arg)
{
    http_server_t *s = arg;
    while (!atomic_load(&s->stopping)) {
        if (atomic_load(&s->active) >= s->cfg.max_connections) {
            osal_sleep_ms(20);          /* full: new connections wait in the listen queue */
            continue;
        }
        uint64_t asked = osal_time_ms();
        net_sock_t sock = net_tcp_accept(s->listener, NULL, 0, POLL_MS);
        if (sock == NET_SOCK_INVALID) {
            if (osal_time_ms() - asked < POLL_MS / 2) {
                osal_sleep_ms(50);      /* an error, not a timeout: do not spin */
            }
            continue;
        }
        conn_start_t *start = malloc(sizeof(*start));
        if (start != NULL) {
            start->server = s;
            start->sock = sock;
            atomic_fetch_add(&s->active, 1);
            if (osal_task_create("http_conn", connection_task, start, s->cfg.stack_bytes,
                                 s->cfg.priority, OSAL_CORE_ANY) != NULL) {
                continue;
            }
            atomic_fetch_sub(&s->active, 1);
            free(start);
        }
        net_close(sock);                /* out of memory */
    }
    net_close(s->listener);
    note_stack(s);
    atomic_store(&s->listener_done, true);
}

http_server_t *http_server_start(const http_server_config_t *config)
{
    if (config == NULL || (config->route_count > 0 && config->routes == NULL)) {
        net_set_error("bad argument");
        return NULL;
    }
    http_server_t *s = calloc(1, sizeof(*s));
    if (s == NULL) {
        net_set_error("out of memory");
        return NULL;
    }
    s->cfg = *config;
    if (s->cfg.port == 0) {
        s->cfg.port = s->cfg.tls ? 443 : 80;
    }
    if (s->cfg.max_connections <= 0) {
        s->cfg.max_connections = 4;
    }
    if (s->cfg.timeout_ms == 0) {
        s->cfg.timeout_ms = 10000;
    }
    if (s->cfg.stack_bytes == 0) {
        s->cfg.stack_bytes = s->cfg.tls ? 6144 : 4096;
    }
    if (s->cfg.priority <= 0) {
        s->cfg.priority = 5;
    }
    atomic_init(&s->stack_free, UINT32_MAX);

    s->listener = net_tcp_listen(s->cfg.port, s->cfg.max_connections);
    if (s->listener == NET_SOCK_INVALID) {
        free(s);
        return NULL;
    }
    if (osal_task_create("http_server", listener_task, s, LISTENER_STACK, s->cfg.priority,
                         OSAL_CORE_ANY) == NULL) {
        net_set_error("out of memory");
        net_close(s->listener);
        free(s);
        return NULL;
    }
    return s;
}

bool http_server_stop(http_server_t *s)
{
    if (s == NULL) {
        return true;
    }
    atomic_store(&s->stopping, true);
    uint64_t deadline = osal_time_ms() + s->cfg.timeout_ms + 2000;
    while (!atomic_load(&s->listener_done) || atomic_load(&s->active) > 0) {
        if (osal_time_ms() > deadline) {
            net_set_error("a handler is still running");
            return false;
        }
        osal_sleep_ms(20);
    }
    free(s);
    return true;
}

uint32_t http_server_stack_free(const http_server_t *s)
{
    unsigned v = (s != NULL) ? atomic_load(&s->stack_free) : UINT32_MAX;
    return v == UINT32_MAX ? 0 : v;
}

int http_server_connection_count(const http_server_t *s)
{
    return s != NULL ? atomic_load(&s->active) : 0;
}

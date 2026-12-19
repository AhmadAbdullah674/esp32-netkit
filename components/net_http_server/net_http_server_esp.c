/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/*
 * net_http_server on Espressif's esp_http_server (and esp_https_server for
 * TLS): the calls of net_http_server.h, mapped onto ESP-IDF's server.
 * Built when CONFIG_NET_HTTP_SERVER_IMPL_ESPRESSIF is set (menuconfig:
 * "Kit: HTTP server"). See the Kconfig help for what differs.
 *
 * How the two fit together:
 *
 *  - httpd accepts the connections, does the TLS handshakes, and reads and
 *    parses the head of every request, all in its one task.
 *  - Two catch-all handlers receive every request. The route table of
 *    net_http_server.h is searched here, so 404, 405 and 500 come out as
 *    they do from the kit's own server.
 *  - httpd would run a handler in its own task, one request at a time.
 *    net_http_server.h promises that a handler may block and that several
 *    run at once, so every request is handed to a task of its own
 *    (httpd_req_async_handler_begin). httpd leaves the connection alone
 *    until that task gives it back.
 *  - WebSocket: httpd answers the upgrade request. The frames are then read
 *    and written by net_ws, over the connection's raw send and receive.
 */
#include "net_http_server.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "esp_event.h"
#include "esp_http_server.h"
#include "esp_https_server.h"
#include "esp_tls_errors.h"
#include "lwip/sockets.h"
#include "net_http_server_priv.h"
#include "net_socket.h"
#include "osal.h"
#include "sdkconfig.h"
#include "storage.h"

#if !CONFIG_HTTPD_WS_SUPPORT
#error "net_http_server on esp_http_server needs CONFIG_HTTPD_WS_SUPPORT (without it httpd refuses every upgrade request)"
#endif
#if CONFIG_HTTPD_QUEUE_WORK_BLOCKING
#error "net_http_server on esp_http_server needs CONFIG_HTTPD_QUEUE_WORK_BLOCKING switched off (it queues work from inside queued work)"
#endif

#define SERVER_STACK        4096    /* httpd's own task; it only parses request heads */
#define SERVER_STACK_TLS    10240   /* the same with TLS: every handshake runs in it too */
#define INTERNAL_SOCKETS    3       /* what httpd opens for itself: listener and two control sockets */
#define CTRL_PORT_BASE      32768   /* httpd talks to its task through a UDP port on 127.0.0.1 */
#define REPLY_HEAD_MAX      256     /* status line and headers of a reply */
#define SKIP_BODY_MAX       8192    /* an unread request body up to this size is read and dropped */

struct http_server {
    http_server_config_t cfg;
    httpd_handle_t httpd;
    atomic_int active;                  /* request tasks alive */
    atomic_bool stopping;
    atomic_uint stack_free;
};

typedef enum { REPLY_NONE, REPLY_BODY, REPLY_DONE } reply_state_t;

struct http_req {
    http_server_t *server;
    httpd_req_t *hreq;          /* httpd's request: a copy that belongs to this request's task */
    int fd;
    ws_t *ws;

    const char *method;
    char *path;                 /* these two point into hreq->uri */
    char *query;
    bool head_only;             /* HEAD: reply without the body */
    bool keep_alive;
    bool upgraded;              /* httpd has already answered this request: 101, WebSocket */
    bool expect_continue;       /* the client waits for "100 Continue" before sending its body */
    bool failed;                /* the connection is of no further use */
    size_t body_left;           /* request body bytes not read yet */
    uint32_t recv_timeout_ms;   /* the receive timeout last set on the socket; 0: httpd's */

    reply_state_t reply;
    bool reply_chunked;
    long reply_left;            /* body bytes still owed; -1 when no length was given */
};

/* Marks a connection that is about to be closed: see close_in_server_task(). */
static const char s_closing;

static void keep_marker(void *ctx)
{
    (void)ctx;                  /* httpd would call free() on the marker otherwise */
}

/* ---- Small helpers ----------------------------------------------------- */

/* Send bytes as they are, past httpd's reply functions. */
static bool raw_send(http_req_t *r, const void *data, size_t len)
{
    const char *p = data;
    while (len > 0 && !r->failed) {
        int n = httpd_send(r->hreq, p, len);
        if (n <= 0) {
            net_set_error("could not send to the client");
            r->failed = true;
        } else {
            p += n;
            len -= (size_t)n;
        }
    }
    return !r->failed;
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
size_t http_req_body_length(const http_req_t *r) { return r->hreq->content_len; }
bool http_req_stopping(const http_req_t *r)      { return atomic_load(&r->server->stopping); }

bool http_req_header(const http_req_t *r, const char *name, char *value, size_t cap)
{
    return cap > 0 && httpd_req_get_hdr_value_str(r->hreq, name, value, cap) == ESP_OK;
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
        if (!raw_send(r, go_on, sizeof(go_on) - 1)) {
            return -1;
        }
    }
    int n = r->failed ? -1 : httpd_req_recv(r->hreq, buf, cap < r->body_left ? cap : r->body_left);
    if (n <= 0) {
        net_set_error(n == HTTPD_SOCK_ERR_TIMEOUT ? "timed out" : "connection closed before the whole body arrived");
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

/* May a reply start now? A client that asked "Expect: 100-continue" is
 * still holding its body back: tell it to go on, unless the reply is an
 * error (then the body is never read and the connection closes). httpd
 * does not answer that header by itself. */
static bool reply_allowed(http_req_t *r, int status)
{
    if (r == NULL || r->reply != REPLY_NONE || r->ws != NULL || r->upgraded) {
        net_set_error("a reply was already sent");
        return false;
    }
    if (r->expect_continue && status < 400) {
        static const char go_on[] = "HTTP/1.1 100 Continue\r\n\r\n";
        r->expect_continue = false;
        return raw_send(r, go_on, sizeof(go_on) - 1);
    }
    return true;
}

/* The status line and headers of a reply written here, not by httpd.
 * Returns the length, or 0 if they do not fit. */
static size_t format_head(char *head, size_t cap, int status, const char *content_type,
                          bool chunked, long content_length, bool close, const char *headers)
{
    return http_format_head(head, cap, status, content_type, chunked, content_length, close, headers);
}

bool http_reply(http_req_t *r, int status, const char *content_type, const void *body, size_t len)
{
    if ((body == NULL && len > 0) || !reply_allowed(r, status)) {
        return false;
    }
    r->reply = REPLY_DONE;

    /* httpd_resp_send() always names a type and gives the length of what
     * it sends. A reply to HEAD gives the length of a body it does not
     * send, and 204 and 304 give none, so those are written here. */
    bool no_body = status == 204 || status == 304;
    if (r->head_only || no_body || content_type == NULL) {
        char head[REPLY_HEAD_MAX];
        size_t n = format_head(head, sizeof(head), status, content_type, false,
                               no_body ? -1 : (long)len, !r->keep_alive, NULL);
        if (n == 0 || !raw_send(r, head, n)) {
            return false;
        }
        return r->head_only || no_body || len == 0 || raw_send(r, body, len);
    }

    char line[48];
    snprintf(line, sizeof(line), "%d %s", status, http_status_text(status));
    httpd_resp_set_status(r->hreq, line);
    httpd_resp_set_type(r->hreq, content_type);
    if (!r->keep_alive) {
        httpd_resp_set_hdr(r->hreq, "Connection", "close");
    }
    if (httpd_resp_send(r->hreq, body, (ssize_t)len) != ESP_OK) {
        net_set_error("could not send to the client");
        r->failed = true;
    }
    return !r->failed;
}

bool http_reply_text(http_req_t *r, int status, const char *text)
{
    return http_reply(r, status, "text/plain", text, text != NULL ? strlen(text) : 0);
}

/* A reply sent in pieces is written here as well: httpd can send pieces
 * only as chunks, with no way to give the length first, and it keeps
 * pointers to the status and type until the first piece goes out. */
bool http_reply_begin(http_req_t *r, int status, const char *content_type,
                      const char *headers, long content_length)
{
    char head[REPLY_HEAD_MAX];
    if (!reply_allowed(r, status)) {
        return false;
    }
    bool no_body = status == 204 || status == 304;
    r->reply_chunked = content_length < 0 && !no_body;
    r->reply_left = no_body ? 0 : content_length;
    size_t n = format_head(head, sizeof(head), status, content_type, r->reply_chunked,
                           no_body ? -1 : content_length, !r->keep_alive, headers);
    if (n == 0) {
        return false;
    }
    r->reply = REPLY_BODY;
    return raw_send(r, head, n);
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
        return raw_send(r, mark, (size_t)n) && raw_send(r, data, len) && raw_send(r, "\r\n", 2);
    }
    if (r->reply_left >= 0) {
        if ((long)len > r->reply_left) {
            net_set_error("more data than the content length given");
            return false;
        }
        r->reply_left -= (long)len;
    }
    return raw_send(r, data, len);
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
            raw_send(r, "0\r\n\r\n", 5);
        } else if (r->reply_left > 0) {
            r->failed = true;           /* shorter than promised: only closing can tell the client */
        }
    }
    r->reply = REPLY_DONE;
}

/* ---- WebSocket --------------------------------------------------------- */

static int ws_io_recv(void *ctx, void *buf, size_t cap, uint32_t timeout_ms)
{
    http_req_t *r = ctx;
    if (!r->server->cfg.tls) {
        /* Wait here: a read that runs into the socket's timeout inside
         * httpd prints a warning every time. */
        int ready = net_wait(r->fd, NET_READABLE, timeout_ms);
        if (ready <= 0) {
            return ready == 0 ? NET_TIMEOUT : NET_ERROR;
        }
    } else {
        /* With TLS, bytes may be waiting already decrypted, where select()
         * does not see them. So the wait is left to the read itself, which
         * returns quietly when the socket's timeout passes. */
        if (timeout_ms == 0) {
            timeout_ms = 1;             /* 0 would mean: wait without end */
        }
        if (timeout_ms != r->recv_timeout_ms) {
            const struct timeval tv = { .tv_sec = timeout_ms / 1000, .tv_usec = (timeout_ms % 1000) * 1000 };
            setsockopt(r->fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
            r->recv_timeout_ms = timeout_ms;
        }
    }
    int n = httpd_socket_recv(r->server->httpd, r->fd, buf, cap, 0);
    if (n > 0) {
        return n;
    }
    if (n == 0) {
        return NET_CLOSED;
    }
    if (n == HTTPD_SOCK_ERR_TIMEOUT || n == ESP_TLS_ERR_SSL_WANT_READ) {
        return NET_TIMEOUT;
    }
    net_set_error("connection lost");
    return NET_ERROR;
}

static bool ws_io_send(void *ctx, const void *data, size_t len, uint32_t timeout_ms)
{
    (void)timeout_ms;           /* the socket's send timeout applies: timeout_ms of the server */
    return raw_send(ctx, data, len);
}

ws_t *http_req_websocket(http_req_t *r)
{
    if (r == NULL || r->reply != REPLY_NONE || r->ws != NULL) {
        net_set_error("a reply was already sent");
        return NULL;
    }
    if (!r->upgraded) {
        http_reply_text(r, 400, "this address expects a WebSocket connection\n");
        net_set_error("not a WebSocket request");
        return NULL;
    }
    /* httpd has sent "101 Switching Protocols". From here on the
     * connection carries frames, which net_ws reads and writes. */
    r->reply = REPLY_DONE;
    r->keep_alive = false;
    const ws_io_t io = { ws_io_recv, ws_io_send, NULL, r };
    r->ws = ws_attach(&io, false, r->server->cfg.timeout_ms);
    if (r->ws == NULL) {
        r->failed = true;
    }
    return r->ws;
}

/* ---- One request ------------------------------------------------------- */

/* Call the request's handler and finish the reply.
 * Returns true if the connection can serve another request. */
static bool serve(http_req_t *r)
{
    http_server_t *s = r->server;
    httpd_req_t *h = r->hreq;
    char value[24];

    r->fd = httpd_req_to_sockfd(h);
    r->method = (h->method >= 0) ? http_method_str((enum http_method)h->method) : "?";
    r->head_only = h->method == HTTP_HEAD;
    r->body_left = h->content_len;

    /* "/path?query": cut in two where it stands (the copy is ours). */
    r->path = (char *)h->uri;
    r->query = strchr(r->path, '?');
    if (r->query != NULL) {
        *r->query++ = '\0';
    } else {
        r->query = r->path + strlen(r->path);       /* the empty string */
    }

    r->keep_alive = !(http_req_header(r, "Connection", value, sizeof(value)) && strcasecmp(value, "close") == 0);
    r->expect_continue = r->body_left > 0 && http_req_header(r, "Expect", value, sizeof(value)) &&
                         strcasecmp(value, "100-continue") == 0;
    r->upgraded = httpd_ws_get_fd_info(s->httpd, r->fd) == HTTPD_WS_CLIENT_WEBSOCKET;

    if (httpd_req_get_hdr_value_len(h, "Transfer-Encoding") > 0) {
        r->keep_alive = false;          /* its body is still on the way and cannot be skipped */
        http_reply_text(r, 411, "send the body with a Content-Length\n");
        return false;
    }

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
    } else if (r->upgraded) {
        /* httpd has said 101 already; all that is left is to close. */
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
    if (r->upgraded) {
        return false;                   /* the handler did not take the WebSocket */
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

/*
 * End a request whose connection must close. Runs in httpd's task (queued
 * work): the close is asked for first and the connection given back
 * second, so httpd takes nothing from it in between. The close itself
 * happens on the task's next round; the marker makes on_request() turn
 * down anything httpd still finds buffered for the connection until then.
 */
static void close_in_server_task(void *arg)
{
    http_req_t *r = arg;
    http_server_t *s = r->server;
    httpd_sess_set_ctx(s->httpd, r->fd, (void *)&s_closing, keep_marker);
    httpd_sess_trigger_close(s->httpd, r->fd);
    httpd_req_async_handler_complete(r->hreq);
    free(r);
    atomic_fetch_sub(&s->active, 1);
}

static void request_task(void *arg)
{
    http_req_t *r = arg;
    http_server_t *s = r->server;

    bool keep = serve(r);
    note_stack(s);
    if (keep) {
        /* httpd watches the connection again and reads its next request. */
        httpd_req_async_handler_complete(r->hreq);
        free(r);
        atomic_fetch_sub(&s->active, 1);
    } else if (httpd_queue_work(s->httpd, close_in_server_task, r) != ESP_OK) {
        close_in_server_task(r);
    }
}

/* httpd calls this in its own task for every request, of any method and
 * path. The request moves to a task of its own; httpd goes back to the
 * other connections. Returning an error makes httpd close the connection. */
static esp_err_t on_request(httpd_req_t *hreq)
{
    http_server_t *s = hreq->user_ctx;

    /* Counted first and checked second, so that http_server_stop() either
     * sees this request or this request sees the stop. */
    atomic_fetch_add(&s->active, 1);
    http_req_t *r = NULL;
    if (!atomic_load(&s->stopping) && hreq->sess_ctx != &s_closing) {
        r = calloc(1, sizeof(*r));
    }
    if (r != NULL && httpd_req_async_handler_begin(hreq, &r->hreq) == ESP_OK) {
        r->server = s;
        if (osal_task_create("http_req", request_task, r, s->cfg.stack_bytes, s->cfg.priority,
                             OSAL_CORE_ANY) != NULL) {
            return ESP_OK;
        }
        httpd_req_async_handler_complete(r->hreq);      /* out of memory */
    }
    free(r);
    atomic_fetch_sub(&s->active, 1);
    return ESP_FAIL;
}

/* Called for every new connection (with TLS: after its handshake). */
static esp_err_t on_open(httpd_handle_t httpd, int fd)
{
    /* A reply is written in several pieces. Without this, each piece
     * after the first would wait for the client to acknowledge the one
     * before, up to 200 ms. */
    int yes = 1;
    (void)httpd;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &yes, sizeof(yes));
    return ESP_OK;
}

/* ---- The server -------------------------------------------------------- */

/* A PEM file from storage, with its final 0. Caller frees. NULL if absent. */
static char *read_pem(const char *path, size_t *len_with_nul)
{
    long size = storage_size(path);
    char *pem = (size > 0) ? malloc((size_t)size + 1) : NULL;
    if (pem != NULL && !storage_read_text(path, pem, (size_t)size + 1)) {
        free(pem);
        pem = NULL;
    }
    if (pem != NULL) {
        *len_with_nul = (size_t)size + 1;
    }
    return pem;
}

static esp_err_t start_tls(http_server_t *s, const httpd_config_t *base)
{
    size_t cert_len = 0, key_len = 0;
    char *cert = read_pem(STORAGE_PATH_SERVER_CERT, &cert_len);
    char *key = read_pem(STORAGE_PATH_SERVER_KEY, &key_len);
    esp_err_t err = ESP_ERR_NOT_FOUND;
    if (cert != NULL && key != NULL) {
        httpd_ssl_config_t ssl = HTTPD_SSL_CONFIG_DEFAULT();
        ssl.httpd = *base;
        ssl.port_secure = s->cfg.port;
        ssl.servercert = (const uint8_t *)cert;
        ssl.servercert_len = cert_len;
        ssl.prvtkey_pem = (const uint8_t *)key;
        ssl.prvtkey_len = key_len;
        ssl.tls_handshake_timeout_ms = s->cfg.timeout_ms;
        err = httpd_ssl_start(&s->httpd, &ssl);     /* keeps its own copies of both */
    }
    if (key != NULL) {
        memset(key, 0, key_len);
    }
    free(key);
    free(cert);
    return err;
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

    if (s->cfg.max_connections > CONFIG_LWIP_MAX_SOCKETS - INTERNAL_SOCKETS) {
        net_set_error("max_connections is more than CONFIG_LWIP_MAX_SOCKETS allows (the server needs 3 itself)");
        free(s);
        return NULL;
    }
    /* httpd reports what it does as events, and prints an error for each
     * one when there is no event loop to post them to. */
    esp_err_t err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        net_set_error("out of memory");
        free(s);
        return NULL;
    }

    httpd_config_t hc = HTTPD_DEFAULT_CONFIG();
    hc.task_priority = (unsigned)s->cfg.priority;
    hc.stack_size = s->cfg.tls ? SERVER_STACK_TLS : SERVER_STACK;
    hc.server_port = s->cfg.port;
    hc.ctrl_port = (uint16_t)(CTRL_PORT_BASE + s->cfg.port % 16384);   /* one per server */
    hc.max_open_sockets = (uint16_t)s->cfg.max_connections;
    hc.backlog_conn = (uint16_t)s->cfg.max_connections;
    hc.max_uri_handlers = 2;
    hc.max_req_hdr_len = HTTP_SERVER_BUFFER_SIZE;
    hc.lru_purge_enable = false;        /* full: new connections wait in the listen queue */
    hc.recv_wait_timeout = (uint16_t)((s->cfg.timeout_ms + 999) / 1000);
    hc.send_wait_timeout = hc.recv_wait_timeout;
    hc.uri_match_fn = httpd_uri_match_wildcard;
    hc.open_fn = on_open;

    if (s->cfg.tls) {
        err = start_tls(s, &hc);
    } else {
        err = httpd_start(&s->httpd, &hc);
    }
    if (err != ESP_OK) {
        if (err == ESP_ERR_NOT_FOUND) {
            net_set_error("no server certificate on the board (" STORAGE_PATH_SERVER_CERT ", "
                          STORAGE_PATH_SERVER_KEY ")");
        } else if (err == ESP_ERR_NO_MEM || err == ESP_ERR_HTTPD_ALLOC_MEM || err == ESP_ERR_HTTPD_TASK) {
            net_set_error("out of memory");
        } else {
            net_set_errorf("the server did not start on port %u (in use, or no socket left)", s->cfg.port);
        }
        free(s);
        return NULL;
    }

    /* Every request comes to on_request(). GET has an entry of its own
     * because httpd answers a WebSocket handshake only for a handler
     * registered for exactly that method. */
    const httpd_uri_t get = {
        .uri = "/*", .method = HTTP_GET, .handler = on_request, .user_ctx = s, .is_websocket = true,
    };
    const httpd_uri_t rest = {
        .uri = "/*", .method = (httpd_method_t)HTTP_ANY, .handler = on_request, .user_ctx = s,
    };
    if (httpd_register_uri_handler(s->httpd, &get) != ESP_OK ||
        httpd_register_uri_handler(s->httpd, &rest) != ESP_OK) {
        net_set_error("out of memory");
        http_server_stop(s);
        return NULL;
    }
    return s;
}

bool http_server_stop(http_server_t *s)
{
    if (s == NULL) {
        return true;
    }
    /* The request tasks use httpd's memory, so they must all be gone
     * before httpd is. New requests are turned down from here on. */
    atomic_store(&s->stopping, true);
    uint64_t deadline = osal_time_ms() + s->cfg.timeout_ms + 2000;
    while (atomic_load(&s->active) > 0) {
        if (osal_time_ms() > deadline) {
            net_set_error("a handler is still running");
            return false;
        }
        osal_sleep_ms(20);
    }
    if (s->cfg.tls) {
        httpd_ssl_stop(s->httpd);
    } else {
        httpd_stop(s->httpd);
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
    if (s == NULL) {
        return 0;
    }
    int fds[s->cfg.max_connections];
    size_t count = (size_t)s->cfg.max_connections;
    return httpd_get_client_list(s->httpd, &count, fds) == ESP_OK ? (int)count : 0;
}

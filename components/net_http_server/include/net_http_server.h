/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/*
 * net_http_server - small HTTP/1.1 server on this device, for http:// and
 * https://, with WebSocket (ws:// and wss://) on the same port.
 *
 *     static void on_hello(http_req_t *req, void *arg)
 *     {
 *         http_reply_text(req, 200, "hello\n");
 *     }
 *
 *     static void on_socket(http_req_t *req, void *arg)
 *     {
 *         ws_t *ws = http_req_websocket(req);
 *         char buf[128];
 *         ws_msg_t msg;
 *         int n;
 *         while (ws != NULL && (n = ws_recv(ws, buf, sizeof(buf), &msg, 60000)) >= 0) {
 *             ws_send_fragment(ws, msg.type, buf, n, msg.final);      // echo
 *         }
 *     }
 *
 *     static const http_route_t routes[] = {
 *         { "GET", "/hello", on_hello,  NULL },
 *         { "GET", "/ws",    on_socket, NULL },
 *     };
 *     http_server_config_t cfg = { .routes = routes, .route_count = 2 };
 *     http_server_t *server = http_server_start(&cfg);
 *
 * Each connection gets its own task, and a handler runs in that task: it
 * may take its time and block, and several handlers may run at once, so
 * protect data they share (osal mutex). A connection serves one request
 * after another (keep-alive) until it is idle for timeout_ms.
 *
 * A handler that does not reply produces status 500.
 *
 * https:// needs the device's certificate and key (see net_tls.h). There
 * are no passwords or client certificates: anyone who can reach the port
 * can call the handlers.
 *
 * Memory per open connection: its task stack plus about 1.4 KB, and for
 * TLS about 23 KB more. Request bodies must come with a Content-Length.
 *
 * Two implementations stand behind these calls: this repo's own (the
 * default, described above) and Espressif's esp_http_server. Choose in
 * menuconfig under "Kit: HTTP server"; the help text there lists what
 * differs with Espressif's.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "net_ws.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Size of each connection's buffer: the longest request line plus headers. */
#ifndef HTTP_SERVER_BUFFER_SIZE
#define HTTP_SERVER_BUFFER_SIZE  1024
#endif

typedef struct http_server http_server_t;
typedef struct http_req http_req_t;         /* one request, valid inside its handler */

typedef void (*http_handler_t)(http_req_t *req, void *arg);

typedef struct {
    const char *method;         /* "GET", "POST", ...; NULL for any. "GET" also serves HEAD. */
    const char *path;           /* "/status", or "/files/" followed by "*" for everything below */
    http_handler_t handler;
    void *arg;                  /* passed to the handler */
} http_route_t;

typedef struct {
    const http_route_t *routes; /* must stay valid while the server runs */
    int route_count;
    bool tls;                   /* serve https:// and wss:// instead of http:// and ws:// */
    uint16_t port;              /* 0: 80, or 443 with tls */
    int max_connections;        /* at the same time; 0: 4. Others wait to be accepted. */
    uint32_t timeout_ms;        /* for each network step, and how long an idle connection is kept; 0: 10000 */
    uint32_t stack_bytes;       /* of each connection task; 0: 4096, or 6144 with tls */
    int priority;               /* of the server's tasks; 0: 5 */
} http_server_config_t;

/* Start listening. Returns NULL on failure (see net_last_error()). */
http_server_t *http_server_start(const http_server_config_t *config);

/* Stop listening and wait for open connections to finish. Returns false,
 * and keeps the server's memory, if a handler is still running after
 * timeout_ms plus 2 s. */
bool http_server_stop(http_server_t *server);

/* Smallest amount of stack, in bytes, any of the server's finished tasks
 * had free. For choosing stack_bytes. */
uint32_t http_server_stack_free(const http_server_t *server);

/* Connections open right now. */
int http_server_connection_count(const http_server_t *server);

/* ---- In a handler: the request ----------------------------------------- */

const char *http_req_method(const http_req_t *req);
const char *http_req_path(const http_req_t *req);      /* "/led", without the query */
const char *http_req_query(const http_req_t *req);     /* "on=1&level=3", or "" */

/* One value of the query, decoded (%20 and + become spaces).
 * False if absent or longer than cap - 1. */
bool http_req_param(const http_req_t *req, const char *name, char *value, size_t cap);

/* A request header, e.g. "Content-Type". Names are not case-sensitive. */
bool http_req_header(const http_req_t *req, const char *name, char *value, size_t cap);

/* Length of the request body, 0 if there is none. */
size_t http_req_body_length(const http_req_t *req);

/* Read the next part of the request body.
 * Returns the byte count, 0 at its end, or -1 on failure. */
int http_req_read(http_req_t *req, void *buf, size_t cap);

/* Read the whole body into buf and add a final 0. Returns its length, or
 * -1 on failure or if it does not fit in cap - 1 bytes. */
int http_req_read_all(http_req_t *req, void *buf, size_t cap);

/* True once http_server_stop() was called: long-running handlers
 * (WebSocket loops) should return. */
bool http_req_stopping(const http_req_t *req);

/* ---- In a handler: the reply ------------------------------------------- */

/* Send a complete reply. content_type may be NULL when there is no body. */
bool http_reply(http_req_t *req, int status, const char *content_type, const void *body, size_t len);

/* The same for text ("text/plain"). */
bool http_reply_text(http_req_t *req, int status, const char *text);

/*
 * Send a reply in pieces:
 *
 *     http_reply_begin(req, 200, "text/csv", NULL, -1);
 *     http_reply_write(req, part, part_len);      as often as needed
 *
 * The reply ends when the handler returns.
 * headers: extra header lines, each ending in "\r\n", or NULL.
 * content_length: the total body length if known, else -1. Or
 * HTTP_LENGTH_UNTIL_CLOSE for a body without an end in sight (a live
 * stream): it is sent as it is, and the connection closes after it.
 */
#define HTTP_LENGTH_UNTIL_CLOSE  (-2L)

bool http_reply_begin(http_req_t *req, int status, const char *content_type,
                      const char *headers, long content_length);
bool http_reply_write(http_req_t *req, const void *data, size_t len);

/* ---- In a handler: WebSocket ------------------------------------------- */

/* Accept the request as a WebSocket and return the connection (net_ws.h).
 * It is valid until the handler returns; the server then closes it, so do
 * not call ws_close(). Returns NULL, after replying with status 400, if
 * the request did not ask for a WebSocket. */
ws_t *http_req_websocket(http_req_t *req);

#ifdef __cplusplus
}
#endif

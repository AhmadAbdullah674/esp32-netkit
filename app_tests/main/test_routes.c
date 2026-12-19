/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/*
 * The board-side handlers of the tests:
 *
 *   GET  /               TEST_HELLO
 *   GET  /query?name=X   X, decoded
 *   GET  /token          the value of the request header X-Token
 *   GET  /host           the value of the request header Host
 *   POST /echo           the request body, read and sent back in pieces
 *   POST /sum            "len=N sum=S" for the request body
 *   GET  /stream?n=N     N lines "line I", as a reply of unknown length
 *   GET  /silent         a handler that forgets to reply (the server says 500)
 *   GET  /ws             WebSocket: every message is echoed with its type
 *   GET  /done?ok=1      the computer reports its verdict (integration tests)
 */
#include "test_routes.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static atomic_int s_done;

int test_routes_done(void)
{
    return atomic_load(&s_done);
}

void test_routes_reset(void)
{
    atomic_store(&s_done, 0);
}

static void on_root(http_req_t *req, void *arg)
{
    http_reply_text(req, 200, TEST_HELLO);
}

static void on_query(http_req_t *req, void *arg)
{
    char name[64];
    if (http_req_param(req, "name", name, sizeof(name))) {
        http_reply_text(req, 200, name);
    } else {
        http_reply_text(req, 400, "no name given\n");
    }
}

static void on_token(http_req_t *req, void *arg)
{
    char token[64];
    if (http_req_header(req, "X-Token", token, sizeof(token))) {
        http_reply_text(req, 200, token);
    } else {
        http_reply_text(req, 400, "no X-Token header\n");
    }
}

static void on_host(http_req_t *req, void *arg)
{
    char host[72] = "";
    http_req_header(req, "Host", host, sizeof(host));
    http_reply_text(req, 200, host);
}

static void on_echo(http_req_t *req, void *arg)
{
    char buf[256];
    int n;
    http_reply_begin(req, 200, "application/octet-stream", NULL, (long)http_req_body_length(req));
    while ((n = http_req_read(req, buf, sizeof(buf))) > 0) {
        http_reply_write(req, buf, (size_t)n);
    }
}

static void on_sum(http_req_t *req, void *arg)
{
    uint8_t buf[256];
    char text[48];
    unsigned len = 0, sum = 0;
    int n;
    while ((n = http_req_read(req, buf, sizeof(buf))) > 0) {
        for (int i = 0; i < n; i++) {
            sum += buf[i];
        }
        len += (unsigned)n;
    }
    snprintf(text, sizeof(text), "len=%u sum=%u", len, sum);
    http_reply_text(req, 200, text);
}

static void on_stream(http_req_t *req, void *arg)
{
    char value[12], line[24];
    int count = http_req_param(req, "n", value, sizeof(value)) ? atoi(value) : 10;
    http_reply_begin(req, 200, "text/plain", NULL, -1);
    for (int i = 0; i < count; i++) {
        int n = snprintf(line, sizeof(line), "line %d\n", i);
        http_reply_write(req, line, (size_t)n);
    }
}

static void on_silent(http_req_t *req, void *arg)
{
}

static void on_ws(http_req_t *req, void *arg)
{
    enum { CAP = 1024 };
    ws_t *ws = http_req_websocket(req);
    uint8_t *buf = malloc(CAP);
    while (ws != NULL && buf != NULL && !http_req_stopping(req)) {
        ws_msg_t msg;
        int n = ws_recv(ws, buf, CAP, &msg, 500);
        if (n == WS_TIMEOUT) {
            continue;
        }
        /* Echo each piece as it comes; a long message never has to fit in memory. */
        if (n < 0 || !ws_send_fragment(ws, msg.type, buf, (size_t)n, msg.final)) {
            break;
        }
    }
    free(buf);
}

static void on_done(http_req_t *req, void *arg)
{
    char ok[4];
    bool passed = http_req_param(req, "ok", ok, sizeof(ok)) && strcmp(ok, "1") == 0;
    http_reply_text(req, 200, "noted\n");
    atomic_store(&s_done, passed ? 1 : -1);
}

const http_route_t test_routes[] = {
    { "GET",  "/",       on_root,   NULL },
    { "GET",  "/query",  on_query,  NULL },
    { "GET",  "/token",  on_token,  NULL },
    { "GET",  "/host",   on_host,   NULL },
    { "POST", "/echo",   on_echo,   NULL },
    { "POST", "/sum",    on_sum,    NULL },
    { "GET",  "/stream", on_stream, NULL },
    { "GET",  "/silent", on_silent, NULL },
    { "GET",  "/ws",     on_ws,     NULL },
    { "GET",  "/done",   on_done,   NULL },
};
const int test_route_count = sizeof(test_routes) / sizeof(test_routes[0]);

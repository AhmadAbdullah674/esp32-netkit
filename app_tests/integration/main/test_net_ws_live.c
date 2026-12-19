/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/* net_ws against the WebSocket test server on the computer
 * (tools/test_server.py, address /ws). Wi-Fi is already connected. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "diag.h"
#include "live.h"
#include "net_socket.h"
#include "net_tls.h"
#include "net_ws.h"
#include "osal.h"
#include "unity.h"

static ws_t *open_ws(const char *scheme, int port, const char *headers)
{
    char url[96];
    live_url(url, sizeof(url), scheme, port, "/ws");
    ws_t *ws = ws_connect(url, headers, 10000);
    TEST_ASSERT_NOT_NULL_MESSAGE(ws, net_last_error());
    return ws;
}

/* Receive one whole message into buf. Returns its length. */
static int recv_message(ws_t *ws, void *buf, size_t cap, ws_type_t *type)
{
    size_t got = 0;
    ws_msg_t msg = { 0 };
    while (!msg.final) {
        TEST_ASSERT_LESS_THAN_MESSAGE(cap, got, "message larger than the test buffer");
        int n = ws_recv(ws, (char *)buf + got, cap - got, &msg, 5000);
        if (n < 0) {
            return n;
        }
        got += (size_t)n;
    }
    *type = msg.type;
    return (int)got;
}

/* Send text and expect the reply text. */
void live_ws_ask(ws_t *ws, const char *text, const char *want)
{
    char buf[64];
    ws_type_t type;
    TEST_ASSERT_TRUE_MESSAGE(ws_send_text(ws, text), net_last_error());
    int n = recv_message(ws, buf, sizeof(buf) - 1, &type);
    TEST_ASSERT_GREATER_OR_EQUAL_MESSAGE(0, n, net_last_error());
    buf[n] = '\0';
    TEST_ASSERT_EQUAL(WS_TEXT, type);
    TEST_ASSERT_EQUAL_STRING(want, buf);
}

/* Send size pattern bytes as one binary message; compare the echo, which
 * the server sends once it has the whole message. */
void live_ws_echo_binary(ws_t *ws, size_t size)
{
    enum { CHUNK = 1024 };
    uint8_t *buf = malloc(CHUNK);
    TEST_ASSERT_NOT_NULL(buf);
    bool ok = ws_send_begin(ws, WS_BINARY, size);
    for (size_t sent = 0; ok && sent < size;) {
        size_t n = size - sent < CHUNK ? size - sent : CHUNK;
        for (size_t i = 0; i < n; i++) {
            buf[i] = live_pattern(sent + i);
        }
        ok = ws_send_part(ws, buf, n);
        sent += n;
    }
    size_t got = 0;
    bool same = ok;
    ws_msg_t msg = { 0 };
    while (same && !msg.final) {
        int n = ws_recv(ws, buf, CHUNK, &msg, 10000);
        same = n >= 0 && msg.type == WS_BINARY;
        for (int i = 0; same && i < n; i++) {
            same = buf[i] == live_pattern(got + (size_t)i);
        }
        got += (size_t)(n > 0 ? n : 0);
    }
    free(buf);
    char note[64];
    snprintf(note, sizeof(note), "binary message of %u bytes: %s", (unsigned)size, ok && same ? "" : net_last_error());
    TEST_ASSERT_TRUE_MESSAGE(ok && same, note);
    TEST_ASSERT_EQUAL_MESSAGE(size, got, note);
}

static void text_and_binary(const char *scheme, int port)
{
    diag_heap_t before, with;
    diag_get_heap(&before);
    ws_t *ws = open_ws(scheme, port, NULL);
    diag_get_heap(&with);
    printf("%s: an open connection uses %u bytes of heap\n", scheme, (unsigned)(before.free - with.free));
    live_ws_ask(ws, "hello from the board", "hello from the board");
    live_ws_ask(ws, "gr\xC3\xBC\xC3\x9F" "e", "gr\xC3\xBC\xC3\x9F" "e");     /* UTF-8 passes through */

    static const size_t sizes[] = { 0, 1, 125, 126, 127, 1000, 65535, 65536 };
    for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
        live_ws_echo_binary(ws, sizes[i]);
    }
    uint64_t start = osal_time_ms();
    live_ws_echo_binary(ws, 200000);
    unsigned ms = (unsigned)(osal_time_ms() - start);
    printf("%s: 200 KB binary message there and back in %u ms (%u kbit/s each way)\n",
           scheme, ms, (unsigned)(2 * 200000 * 8 / (ms > 0 ? ms : 1)));
    ws_close(ws);
}

TEST_CASE("live: ws text and binary messages up to 200 KB", "[live]")
{
    text_and_binary("ws", LIVE_HTTP);
}

/* The connection must have been opened with the subprotocol "kit-test". */
void live_ws_server_messages(ws_t *ws)
{
    enum { CAP = 1024 };
    uint8_t *buf = malloc(CAP);
    TEST_ASSERT_NOT_NULL(buf);
    ws_type_t type;
    ws_msg_t msg = { 0 };

    /* Our extra header reached the server. */
    live_ws_ask(ws, "proto", "kit-test");
    /* The server pings; only if our pong carries its data does it send this text. */
    live_ws_ask(ws, "ping-me", "pong-ok");
    /* Three fragments with a ping in between arrive as one message. */
    live_ws_ask(ws, "fragments", "fragmented");
    /* Our own ping is answered. */
    TEST_ASSERT_TRUE(ws_ping(ws));
    live_ws_ask(ws, "after ping", "after ping");
    TEST_ASSERT_EQUAL(1, ws_pong_count(ws));
    /* A message sent as fragments is put together by the server. */
    TEST_ASSERT_TRUE(ws_send_fragment(ws, WS_TEXT, "in ", 3, false));
    TEST_ASSERT_TRUE(ws_send_fragment(ws, WS_TEXT, "three ", 6, false));
    TEST_ASSERT_TRUE(ws_send_fragment(ws, WS_TEXT, "parts", 5, true));
    TEST_ASSERT_EQUAL(14, recv_message(ws, buf, CAP, &type));
    TEST_ASSERT_EQUAL_STRING_LEN("in three parts", buf, 14);

    /* An empty binary message. */
    TEST_ASSERT_TRUE(ws_send_text(ws, "empty"));
    TEST_ASSERT_EQUAL(0, ws_recv(ws, buf, CAP, &msg, 5000));
    TEST_ASSERT_TRUE(msg.final);
    TEST_ASSERT_EQUAL(WS_BINARY, msg.type);

    /* 70 KB from the server, read through a 1 KB buffer. */
    TEST_ASSERT_TRUE(ws_send_text(ws, "big:70000"));
    size_t got = 0;
    bool same = true;
    msg.final = false;
    while (same && !msg.final) {
        int n = ws_recv(ws, buf, CAP, &msg, 5000);
        same = n >= 0 && msg.type == WS_BINARY;
        for (int i = 0; same && i < n; i++) {
            same = buf[i] == live_pattern(got + (size_t)i);
        }
        got += (size_t)(n > 0 ? n : 0);
    }
    free(buf);
    TEST_ASSERT_TRUE_MESSAGE(same, "data lost or changed");
    TEST_ASSERT_EQUAL(70000, got);
}

TEST_CASE("live: ws what the server sends: ping, fragments, big and empty messages", "[live]")
{
    ws_t *ws = open_ws("ws", LIVE_HTTP, "Sec-WebSocket-Protocol: kit-test\r\n");
    live_ws_server_messages(ws);
    ws_close(ws);
}

TEST_CASE("live: ws closing, by the server and by a dropped connection", "[live]")
{
    char buf[32];
    ws_msg_t msg;

    ws_t *ws = open_ws("ws", LIVE_HTTP, NULL);
    TEST_ASSERT_TRUE(ws_send_text(ws, "close-me"));
    TEST_ASSERT_EQUAL(WS_CLOSED, ws_recv(ws, buf, sizeof(buf), &msg, 5000));
    TEST_ASSERT_EQUAL(4001, ws_close_code(ws));
    TEST_ASSERT_FALSE_MESSAGE(ws_send_text(ws, "too late"), "sent on a closed WebSocket");
    ws_close(ws);

    ws = open_ws("ws", LIVE_HTTP, NULL);
    TEST_ASSERT_TRUE(ws_send_text(ws, "drop"));
    TEST_ASSERT_EQUAL(WS_CLOSED, ws_recv(ws, buf, sizeof(buf), &msg, 5000));
    TEST_ASSERT_EQUAL(1006, ws_close_code(ws));
    ws_close(ws);

    /* Not a WebSocket address. */
    char url[96];
    live_url(url, sizeof(url), "ws", LIVE_HTTP, "/hello");
    TEST_ASSERT_NULL(ws_connect(url, NULL, 5000));
    TEST_ASSERT_EQUAL_STRING("the server refused the WebSocket (status 200)", net_last_error());
}

TEST_CASE("live: wss text and binary messages up to 200 KB", "[live]")
{
    live_need_tls();
    text_and_binary("wss", LIVE_HTTPS);
    TEST_ASSERT_EQUAL(0, net_tls_open_count());
}

TEST_CASE("live: wss refuses a certificate from an unknown issuer", "[live]")
{
    char url[96];
    live_need_tls();
    live_url(url, sizeof(url), "wss", LIVE_WRONG_ISSUER, "/ws");
    TEST_ASSERT_NULL(ws_connect(url, NULL, 10000));
    TEST_ASSERT_EQUAL_STRING("unknown certificate issuer", net_last_error());
}

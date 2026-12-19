/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/* net_ws_h2: several WebSockets on one connection to the HTTP/2 test server
 * on the computer (tools/h2_server.py). Wi-Fi is already connected. */

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "diag.h"
#include "live.h"
#include "net_socket.h"
#include "net_tls.h"
#include "net_ws_h2.h"
#include "osal.h"
#include "unity.h"

enum { COUNT = 3 };

static ws_h2_t *open_h2(const char *scheme, int port)
{
    char url[96];
    live_url(url, sizeof(url), scheme, port, "");
    ws_h2_t *h2 = ws_h2_open(url, 10000);
    TEST_ASSERT_NOT_NULL_MESSAGE(h2, net_last_error());
    return h2;
}

static ws_t *open_ws(ws_h2_t *h2, const char *path, const char *headers)
{
    ws_t *ws = ws_h2_connect(h2, path, headers);
    TEST_ASSERT_NOT_NULL_MESSAGE(ws, net_last_error());
    return ws;
}

static unsigned heap_free(void)
{
    diag_heap_t heap;
    diag_get_heap(&heap);
    return heap.free;
}

/* ---- What works --------------------------------------------------------- */

static void share(const char *scheme, int port)
{
    ws_t *ws[COUNT];
    char text[32];
    unsigned before = heap_free();
    uint64_t start = osal_time_ms();
    ws_h2_t *h2 = open_h2(scheme, port);
    unsigned open_ms = (unsigned)(osal_time_ms() - start);
    unsigned with_connection = heap_free();
    start = osal_time_ms();
    for (int i = 0; i < COUNT; i++) {
        ws[i] = open_ws(h2, "/ws", NULL);
    }
    printf("%s: connection open in %u ms, %d WebSockets on it in %u ms; "
           "heap: %u bytes for the connection, %u for each WebSocket\n",
           scheme, open_ms, COUNT, (unsigned)(osal_time_ms() - start),
           before - with_connection, (with_connection - heap_free()) / COUNT);

    /* Each gets its own replies, also when all have asked before the first reads. */
    for (int round = 0; round < 3; round++) {
        for (int i = 0; i < COUNT; i++) {
            snprintf(text, sizeof(text), "socket %d round %d", i, round);
            TEST_ASSERT_TRUE_MESSAGE(ws_send_text(ws[i], text), net_last_error());
        }
        for (int i = COUNT - 1; i >= 0; i--) {
            char want[32];
            ws_msg_t msg;
            int n = ws_recv(ws[i], text, sizeof(text) - 1, &msg, 5000);
            TEST_ASSERT_GREATER_THAN_MESSAGE(0, n, net_last_error());
            TEST_ASSERT_TRUE(msg.final);
            text[n] = '\0';
            snprintf(want, sizeof(want), "socket %d round %d", i, round);
            TEST_ASSERT_EQUAL_STRING(want, text);
        }
    }
    /* Sizes around the limits of WebSocket frames and of the buffers. */
    static const size_t sizes[] = { 0, 1, 125, 126, 127, 1000, 4095, 4096, 4097, 65535, 65536 };
    for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
        live_ws_echo_binary(ws[i % COUNT], sizes[i]);
    }

    /* One ends, the others go on, and a new one takes its place. */
    ws_close(ws[1]);
    live_ws_ask(ws[0], "still here", "still here");
    ws[1] = open_ws(h2, "/ws", NULL);
    live_ws_ask(ws[1], "new", "new");
    live_ws_ask(ws[2], "here too", "here too");

    TEST_ASSERT_FALSE_MESSAGE(ws_h2_close(h2), "closed under its WebSockets");
    TEST_ASSERT_EQUAL_STRING("close the WebSockets on this connection first", net_last_error());
    for (int i = 0; i < COUNT; i++) {
        ws_close(ws[i]);
    }
    TEST_ASSERT_TRUE(ws_h2_is_open(h2));
    TEST_ASSERT_TRUE(ws_h2_close(h2));
}

TEST_CASE("live: ws over http/2: three WebSockets on one connection, without TLS", "[live]")
{
    share("ws", LIVE_H2_PLAIN);
}

TEST_CASE("live: ws over http/2: three WebSockets on one TLS connection", "[live]")
{
    live_need_tls();
    share("wss", LIVE_H2);
    TEST_ASSERT_EQUAL(0, net_tls_open_count());
}

TEST_CASE("live: ws over http/2: pings, fragments, empty and long messages", "[live]")
{
    ws_h2_t *h2 = open_h2("ws", LIVE_H2_PLAIN);
    ws_t *ws = open_ws(h2, "/ws", "Sec-WebSocket-Protocol: kit-test\r\nX-Other: yes\r\n");
    live_ws_server_messages(ws);
    uint64_t start = osal_time_ms();
    live_ws_echo_binary(ws, 200000);
    unsigned ms = (unsigned)(osal_time_ms() - start);
    printf("ws over http/2: 200 KB binary message there and back in %u ms (%u kbit/s each way)\n",
           ms, (unsigned)(2 * 200000 * 8 / (ms > 0 ? ms : 1)));
    ws_close(ws);
    TEST_ASSERT_TRUE(ws_h2_close(h2));
}

TEST_CASE("live: ws over http/2: a WebSocket that is not read does not stop the others", "[live]")
{
    uint8_t buf[256];
    ws_msg_t msg = { 0 };
    ws_h2_t *h2 = open_h2("ws", LIVE_H2_PLAIN);
    ws_t *slow = open_ws(h2, "/ws", NULL);
    ws_t *other = open_ws(h2, "/ws", NULL);

    /* The server may send only as much of this as the buffer holds. More
     * than the whole connection's first allowance (64 KB) then goes over
     * the other one. */
    TEST_ASSERT_TRUE(ws_send_text(slow, "big:50000"));
    for (int i = 0; i < 5; i++) {
        live_ws_echo_binary(other, 20000);
    }
    size_t got = 0;
    bool same = true;
    while (same && !msg.final) {
        int n = ws_recv(slow, buf, sizeof(buf), &msg, 5000);
        same = n >= 0;
        for (int i = 0; same && i < n; i++) {
            same = buf[i] == live_pattern(got + (size_t)i);
        }
        got += (size_t)(n > 0 ? n : 0);
    }
    TEST_ASSERT_TRUE_MESSAGE(same, "data lost or changed");
    TEST_ASSERT_EQUAL(50000, got);
    ws_close(slow);
    ws_close(other);
    TEST_ASSERT_TRUE(ws_h2_close(h2));
}

/* Sends more than the server takes, in a task of its own. */
typedef struct {
    ws_t *ws;
    osal_queue_t done;
    bool sent;
    char why[64];
} sender_t;

static void send_task(void *arg)
{
    static const uint8_t part[1000];
    sender_t *s = arg;
    s->sent = ws_send_begin(s->ws, WS_BINARY, 100 * sizeof(part));
    for (int i = 0; i < 100 && s->sent; i++) {
        s->sent = ws_send_part(s->ws, part, sizeof(part));
    }
    snprintf(s->why, sizeof(s->why), "%s", net_last_error());
    const uint8_t one = 1;
    osal_queue_send(s->done, &one, OSAL_WAIT_FOREVER);
}

TEST_CASE("live: ws over http/2: a server that does not read holds up one WebSocket only", "[live]")
{
    char url[96];
    uint8_t one;
    live_url(url, sizeof(url), "ws", LIVE_H2_PLAIN, "");
    ws_h2_t *h2 = ws_h2_open(url, 3000);
    TEST_ASSERT_NOT_NULL_MESSAGE(h2, net_last_error());
    static sender_t sender;         /* static: its task goes on for a while if the test fails */
    sender = (sender_t){ .ws = open_ws(h2, "/ws-deaf", NULL), .done = osal_queue_create(1, 1) };
    ws_t *other = open_ws(h2, "/ws", NULL);
    TEST_ASSERT_NOT_NULL(osal_task_create("sender", send_task, &sender, 4096, 5, OSAL_CORE_ANY));

    /* 64 KB go out. Then that task waits, for up to 3 s, and the other
     * WebSocket is as quick as ever. */
    int rounds = 0;
    while (!osal_queue_recv(sender.done, &one, OSAL_NO_WAIT)) {
        live_ws_echo_binary(other, 5000);
        rounds++;
    }
    printf("ws over http/2: %d echoes of 5 KB while the other sender waited\n", rounds);
    TEST_ASSERT_GREATER_THAN(5, rounds);
    TEST_ASSERT_FALSE_MESSAGE(sender.sent, "the server cannot have taken all of it");
    TEST_ASSERT_EQUAL_STRING("timed out", sender.why);
    TEST_ASSERT_FALSE_MESSAGE(ws_send_text(sender.ws, "more"), "that WebSocket is of no use any more");
    live_ws_ask(other, "still here", "still here");
    ws_close(sender.ws);
    ws_close(other);
    osal_queue_delete(sender.done);
    TEST_ASSERT_TRUE(ws_h2_close(h2));
}

TEST_CASE("live: ws over http/2: one task serves three WebSockets", "[live]")
{
    enum { MESSAGES = 10 };
    ws_t *ws[COUNT];
    int seen[COUNT] = { 0 }, bytes[COUNT] = { 0 };
    char buf[64];
    ws_msg_t msg;
    ws_h2_t *h2 = open_h2("ws", LIVE_H2_PLAIN);
    for (int i = 0; i < COUNT; i++) {
        ws[i] = open_ws(h2, "/ws", NULL);
    }
    TEST_ASSERT_FALSE_MESSAGE(ws_h2_wait(h2, ws, COUNT, 100), "nothing was sent yet");
    for (int m = 0; m < MESSAGES; m++) {
        for (int i = 0; i < COUNT; i++) {
            TEST_ASSERT_TRUE(ws_send_text(ws[i], "tick"));
        }
    }
    while (seen[0] + seen[1] + seen[2] < COUNT * MESSAGES) {
        TEST_ASSERT_TRUE_MESSAGE(ws_h2_wait(h2, ws, COUNT, 5000), "replies are missing");
        for (int i = 0; i < COUNT; i++) {
            int n;
            while ((n = ws_recv(ws[i], buf, sizeof(buf), &msg, 0)) >= 0) {
                bytes[i] += n;
                seen[i] += msg.final ? 1 : 0;
            }
            TEST_ASSERT_EQUAL_MESSAGE(WS_TIMEOUT, n, net_last_error());     /* not closed, no error */
        }
    }
    for (int i = 0; i < COUNT; i++) {
        TEST_ASSERT_EQUAL(MESSAGES, seen[i]);
        TEST_ASSERT_EQUAL(MESSAGES * 4, bytes[i]);
        ws_close(ws[i]);
    }
    TEST_ASSERT_TRUE(ws_h2_close(h2));
}

TEST_CASE("live: ws over http/2: a task waits for its own WebSockets only", "[live]")
{
    char buf[32];
    ws_msg_t msg;
    ws_h2_t *h2 = open_h2("ws", LIVE_H2_PLAIN);
    ws_t *mine = open_ws(h2, "/ws", NULL);
    ws_t *other = open_ws(h2, "/ws", NULL);
    ws_t *list[COUNT] = { NULL, mine, NULL };       /* NULL: a place where none is open */

    /* Something arrives for the other one, which another task would read. */
    TEST_ASSERT_TRUE(ws_send_text(other, "not for me"));
    TEST_ASSERT_TRUE(ws_h2_wait(h2, &other, 1, 5000));
    uint64_t start = osal_time_ms();
    TEST_ASSERT_FALSE_MESSAGE(ws_h2_wait(h2, list, COUNT, 300), "woken for a WebSocket not in the list");
    TEST_ASSERT_FALSE(ws_h2_wait(h2, NULL, 0, 100));
    TEST_ASSERT_GREATER_OR_EQUAL_MESSAGE(380, (int)(osal_time_ms() - start), "did not wait");

    TEST_ASSERT_TRUE(ws_send_text(mine, "for me"));
    TEST_ASSERT_TRUE(ws_h2_wait(h2, list, COUNT, 5000));
    TEST_ASSERT_EQUAL(6, ws_recv(mine, buf, sizeof(buf), &msg, 0));
    TEST_ASSERT_EQUAL(10, ws_recv(other, buf, sizeof(buf), &msg, 0));
    ws_close(mine);
    ws_close(other);
    TEST_ASSERT_TRUE(ws_h2_close(h2));
}

/* Sends long messages one after the other, as fast as it can. */
typedef struct {
    ws_t *ws;
    osal_queue_t done;
    atomic_bool stop;
    bool ok;
    unsigned sent;
} bulk_t;

static void bulk_task(void *arg)
{
    static const uint8_t data[20000];
    bulk_t *b = arg;
    b->ok = true;
    while (!b->stop && b->ok) {
        b->ok = ws_send_binary(b->ws, data, sizeof(data));
        b->sent += b->ok ? sizeof(data) : 0;
    }
    const uint8_t one = 1;
    osal_queue_send(b->done, &one, OSAL_WAIT_FOREVER);
}

TEST_CASE("live: ws over http/2: a WebSocket stays quick while others send all the time", "[live]")
{
    enum { BULK = 2, ROUNDS = 40 };
    static bulk_t bulk[BULK];       /* static: the tasks go on for a while if the test fails */
    char text[32];
    ws_msg_t msg;
    uint8_t one;
    /* The quick one is opened last, and its task has the lowest priority:
     * neither may make it wait for the others' messages. */
    ws_h2_t *h2 = open_h2("ws", LIVE_H2_PLAIN);
    for (int i = 0; i < BULK; i++) {
        bulk[i] = (bulk_t){ .ws = open_ws(h2, "/ws", NULL), .done = osal_queue_create(1, 1), .stop = false };
        TEST_ASSERT_TRUE(ws_send_text(bulk[i].ws, "quiet"));
    }
    ws_t *quick = open_ws(h2, "/ws", NULL);
    unsigned alone = 0, longest = 0, longest_look = 0;
    for (int round = 0; round < 2 * ROUNDS; round++) {
        if (round == ROUNDS) {
            for (int i = 0; i < BULK; i++) {
                TEST_ASSERT_NOT_NULL(osal_task_create("bulk", bulk_task, &bulk[i], 4096, 3 + i, OSAL_CORE_ANY));
            }
        }
        uint64_t start = osal_time_ms();
        TEST_ASSERT_TRUE_MESSAGE(ws_send_text(quick, "quick"), net_last_error());
        int n;
        do {
            uint64_t look = osal_time_ms();
            n = ws_recv(quick, text, sizeof(text), &msg, 0);
            unsigned ms = (unsigned)(osal_time_ms() - look);
            longest_look = ms > longest_look ? ms : longest_look;
            if (n == WS_TIMEOUT) {
                osal_sleep_ms(10);
            }
        } while (n == WS_TIMEOUT && osal_time_ms() - start < 10000);
        TEST_ASSERT_EQUAL_MESSAGE(5, n, net_last_error());
        unsigned ms = (unsigned)(osal_time_ms() - start);
        if (round < ROUNDS) {
            alone = ms > alone ? ms : alone;
        } else {
            longest = ms > longest ? ms : longest;
        }
    }
    unsigned total = 0;
    for (int i = 0; i < BULK; i++) {
        bulk[i].stop = true;
        osal_queue_recv(bulk[i].done, &one, OSAL_WAIT_FOREVER);
        osal_queue_delete(bulk[i].done);
        TEST_ASSERT_TRUE_MESSAGE(bulk[i].ok, "a long message failed");
        total += bulk[i].sent;
        /* All of it has arrived. */
        char want[32];
        snprintf(want, sizeof(want), "%u bytes", bulk[i].sent);
        live_ws_ask(bulk[i].ws, "count", want);
        ws_close(bulk[i].ws);
    }
    printf("ws over http/2: a short message and its echo took at most %u ms alone and %u ms while "
           "others sent %u KB; ws_recv() without waiting at most %u ms\n",
           alone, longest, total / 1000, longest_look);
    TEST_ASSERT_GREATER_THAN_MESSAGE(100000, total, "the long messages made no progress");
    TEST_ASSERT_LESS_THAN_MESSAGE(1000, longest, "held up by the others");
    TEST_ASSERT_LESS_THAN_MESSAGE(100, longest_look, "ws_recv() waited although told not to");
    ws_close(quick);
    TEST_ASSERT_TRUE(ws_h2_close(h2));
}

/* ---- What ends, and what is refused ------------------------------------- */

TEST_CASE("live: ws over http/2: one WebSocket ends, the others stay", "[live]")
{
    char buf[32];
    ws_msg_t msg;
    ws_h2_t *h2 = open_h2("ws", LIVE_H2_PLAIN);
    ws_t *stays = open_ws(h2, "/ws", NULL);

    ws_t *ws = open_ws(h2, "/ws", NULL);
    TEST_ASSERT_TRUE(ws_send_text(ws, "close-me"));
    TEST_ASSERT_EQUAL(WS_CLOSED, ws_recv(ws, buf, sizeof(buf), &msg, 5000));
    TEST_ASSERT_EQUAL(4001, ws_close_code(ws));
    TEST_ASSERT_FALSE_MESSAGE(ws_send_text(ws, "too late"), "sent on a closed WebSocket");
    ws_close(ws);

    ws = open_ws(h2, "/ws", NULL);
    TEST_ASSERT_TRUE(ws_send_text(ws, "drop"));
    TEST_ASSERT_EQUAL(WS_CLOSED, ws_recv(ws, buf, sizeof(buf), &msg, 5000));
    TEST_ASSERT_EQUAL(1006, ws_close_code(ws));
    ws_close(ws);

    ws = open_ws(h2, "/ws-reset", NULL);
    TEST_ASSERT_EQUAL(WS_ERROR, ws_recv(ws, buf, sizeof(buf), &msg, 5000));
    TEST_ASSERT_EQUAL_STRING("the WebSocket's stream was reset (INTERNAL_ERROR)", net_last_error());
    ws_close(ws);

    TEST_ASSERT_NULL(ws_h2_connect(h2, "/no-such-address", NULL));
    TEST_ASSERT_EQUAL_STRING("the server refused the WebSocket (status 404)", net_last_error());
    uint64_t start = osal_time_ms();
    TEST_ASSERT_NULL(ws_h2_connect(h2, "/ws-refused?size=9000", NULL));     /* more than its buffer holds */
    TEST_ASSERT_EQUAL_STRING("the server refused the WebSocket (status 403)", net_last_error());
    TEST_ASSERT_LESS_THAN_MESSAGE(450, (int)(osal_time_ms() - start), "waited for the rest of the refusal");
    TEST_ASSERT_NULL(ws_h2_connect(h2, "/ws", "not a header line\r\n"));
    TEST_ASSERT_EQUAL_STRING("bad header line in the request (expected \"Name: value\")", net_last_error());

    /* The server now allows two at a time. */
    ws = open_ws(h2, "/ws?limit=2", NULL);
    TEST_ASSERT_NULL(ws_h2_connect(h2, "/ws", NULL));
    TEST_ASSERT_EQUAL_STRING("the server allows no more than 2 WebSockets on this connection", net_last_error());
    ws_close(ws);
    ws = open_ws(h2, "/ws", NULL);

    live_ws_ask(stays, "after all that", "after all that");
    ws_close(ws);
    ws_close(stays);
    TEST_ASSERT_TRUE(ws_h2_close(h2));
}

TEST_CASE("live: ws over http/2: the connection ends, all WebSockets report it", "[live]")
{
    char buf[32];
    ws_msg_t msg;
    ws_h2_t *h2 = open_h2("ws", LIVE_H2_PLAIN);
    ws_t *one = open_ws(h2, "/ws", NULL);
    ws_t *two = open_ws(h2, "/ws", NULL);
    live_ws_ask(one, "hello", "hello");

    ws_t *three = ws_h2_connect(h2, "/ws-hangup", NULL);    /* open only for a moment, or not at all */
    TEST_ASSERT_EQUAL(WS_CLOSED, ws_recv(one, buf, sizeof(buf), &msg, 5000));
    TEST_ASSERT_EQUAL(1006, ws_close_code(one));
    TEST_ASSERT_FALSE(ws_send_text(two, "anyone?"));
    TEST_ASSERT_FALSE(ws_h2_is_open(h2));
    ws_t *all[] = { one, two, three };
    TEST_ASSERT_TRUE_MESSAGE(ws_h2_wait(h2, all, COUNT, 0), "the end must be reported");
    TEST_ASSERT_NULL(ws_h2_connect(h2, "/ws", NULL));
    TEST_ASSERT_EQUAL_STRING("the server closed the connection", net_last_error());
    ws_close(one);
    ws_close(two);
    ws_close(three);
    TEST_ASSERT_TRUE(ws_h2_close(h2));

    h2 = open_h2("ws", LIVE_H2_PLAIN);
    one = open_ws(h2, "/ws", NULL);
    live_ws_ask(one, "back again", "back again");
    ws_close(one);
    TEST_ASSERT_TRUE(ws_h2_close(h2));
}

TEST_CASE("live: ws over http/2: the server takes no new ones, the old ones go on", "[live]")
{
    ws_h2_t *h2 = open_h2("ws", LIVE_H2_PLAIN);
    ws_t *old = open_ws(h2, "/ws", NULL);
    ws_t *last = open_ws(h2, "/ws-goaway", NULL);
    live_ws_ask(last, "still served", "still served");
    TEST_ASSERT_NULL(ws_h2_connect(h2, "/ws", NULL));
    TEST_ASSERT_EQUAL_STRING("the server takes no new WebSockets on this connection", net_last_error());
    live_ws_ask(old, "this one too", "this one too");
    TEST_ASSERT_TRUE(ws_h2_is_open(h2));

    /* With the last WebSocket the connection ends, though the server keeps
     * it: an app has to see that it needs a new one. */
    ws_close(old);
    ws_close(last);
    TEST_ASSERT_FALSE_MESSAGE(ws_h2_is_open(h2), "open, but of no use");
    TEST_ASSERT_TRUE(ws_h2_close(h2));
}

TEST_CASE("live: ws over http/2: servers without it are refused with the reason", "[live]")
{
    char url[96];
    live_need_tls();
    /* HTTP/1.1 only, with and without TLS. */
    live_url(url, sizeof(url), "wss", LIVE_HTTPS, "");
    TEST_ASSERT_NULL(ws_h2_open(url, 10000));
    TEST_ASSERT_EQUAL_STRING("the server does not speak HTTP/2 on this port", net_last_error());
    live_url(url, sizeof(url), "wss", LIVE_NO_PROTOCOL, "");
    TEST_ASSERT_NULL(ws_h2_open(url, 10000));
    TEST_ASSERT_EQUAL_STRING("the server does not speak HTTP/2 on this port", net_last_error());
    live_url(url, sizeof(url), "ws", LIVE_HTTP, "");
    TEST_ASSERT_NULL(ws_h2_open(url, 3000));
    /* HTTP/2, but no WebSockets: the gRPC server. */
    live_url(url, sizeof(url), "ws", LIVE_GRPC_PLAIN, "");
    TEST_ASSERT_NULL(ws_h2_open(url, 10000));
    TEST_ASSERT_EQUAL_STRING("the server does not offer WebSockets over HTTP/2", net_last_error());
    TEST_ASSERT_EQUAL(0, net_tls_open_count());
}

TEST_CASE("live: ws over http/2: opening and closing leaves no memory behind", "[live]")
{
    unsigned before = 0;
    for (int i = 0; i < 6; i++) {
        ws_h2_t *h2 = open_h2("ws", LIVE_H2_PLAIN);
        ws_t *a = open_ws(h2, "/ws", NULL);
        ws_t *b = open_ws(h2, "/ws", NULL);
        live_ws_ask(a, "a", "a");
        ws_close(b);
        ws_close(a);
        TEST_ASSERT_TRUE(ws_h2_close(h2));
        osal_sleep_ms(100);     /* the ended task's stack is freed by the idle task */
        if (i == 0) {
            before = heap_free();   /* after the first use of everything */
        }
    }
    unsigned after = heap_free();
    printf("ws over http/2: heap %u bytes before, %u after 5 more connections\n", before, after);
    /* A closed TCP connection is remembered for a while (about 100 bytes each). */
    TEST_ASSERT_LESS_THAN(1500, (int)(before - after));
}

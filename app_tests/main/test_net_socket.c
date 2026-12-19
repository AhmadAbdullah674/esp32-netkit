/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/* On-device tests for components/net_socket.
 *
 * Self-contained: the other end is a small echo server running on the board
 * itself, reached through the loopback address 127.0.0.1. No Wi-Fi needed.
 * Tests against a real network are in app_tests/integration. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "net_socket.h"
#include "osal.h"
#include "unity.h"

#define LOOPBACK        "127.0.0.1"
#define ECHO_PORT       7801    /* TCP and UDP echo */
#define CLOSE_PORT      7802    /* TCP: accepts, then closes at once */
#define UNUSED_PORT     7803    /* nothing listens */
#define LATE_PORT       7804    /* TCP: see the test of long timeouts */

/* ---- Echo server on the board (uses the server half of net_socket) ----- */

static void tcp_echo_task(void *arg)
{
    net_sock_t listener = net_tcp_listen(ECHO_PORT, 2);
    uint8_t *buf = malloc(1024);
    *(volatile bool *)arg = (listener != NET_SOCK_INVALID && buf != NULL);
    for (;;) {
        net_sock_t conn = net_tcp_accept(listener, NULL, 0, 60000);
        if (conn == NET_SOCK_INVALID) {
            continue;
        }
        int n;
        while ((n = net_tcp_recv(conn, buf, 1024, 5000)) > 0) {
            if (!net_tcp_send(conn, buf, (size_t)n, 5000)) {
                break;
            }
        }
        net_close(conn);
    }
}

static void tcp_close_task(void *arg)
{
    (void)arg;
    net_sock_t listener = net_tcp_listen(CLOSE_PORT, 2);
    for (;;) {
        net_close(net_tcp_accept(listener, NULL, 0, 60000));
    }
}

static void udp_echo_task(void *arg)
{
    (void)arg;
    net_sock_t sock = net_udp_open(ECHO_PORT);
    static uint8_t buf[1500];
    char ip[NET_IP_TEXT_LEN];
    uint16_t port;
    for (;;) {
        int n = net_udp_recv_from(sock, buf, sizeof(buf), ip, sizeof(ip), &port, 60000);
        if (n >= 0) {
            net_udp_send_to(sock, ip, port, buf, (size_t)n);
        }
    }
}

static void start_servers(void)
{
    static bool started;
    static volatile bool ready;
    if (started) {
        return;
    }
    TEST_ASSERT_TRUE(net_stack_init());
    TEST_ASSERT_NOT_NULL(osal_task_create("t_echo", tcp_echo_task, (void *)&ready, 4096, 6, OSAL_CORE_ANY));
    TEST_ASSERT_NOT_NULL(osal_task_create("t_close", tcp_close_task, NULL, 3072, 6, OSAL_CORE_ANY));
    TEST_ASSERT_NOT_NULL(osal_task_create("t_udp", udp_echo_task, NULL, 4096, 6, OSAL_CORE_ANY));
    osal_sleep_ms(200);
    TEST_ASSERT_TRUE_MESSAGE(ready, "echo server did not start");
    started = true;
}

/* ---- Tests ------------------------------------------------------------- */

TEST_CASE("socket: addresses are parsed, bad input is rejected", "[net_socket]")
{
    char ip[NET_IP_TEXT_LEN], small[8];
    start_servers();
    TEST_ASSERT_TRUE(net_resolve("127.0.0.1", ip, sizeof(ip)));
    TEST_ASSERT_EQUAL_STRING("127.0.0.1", ip);
    TEST_ASSERT_TRUE(net_resolve("10.1.2.3", ip, sizeof(ip)));
    TEST_ASSERT_EQUAL_STRING("10.1.2.3", ip);

    TEST_ASSERT_FALSE(net_resolve("", ip, sizeof(ip)));
    TEST_ASSERT_FALSE(net_resolve(NULL, ip, sizeof(ip)));
    TEST_ASSERT_FALSE(net_resolve("127.0.0.1", small, sizeof(small)));
    TEST_ASSERT_EQUAL_INT(NET_SOCK_INVALID, net_tcp_connect("", ECHO_PORT, 500));
    TEST_ASSERT_FALSE(net_tcp_send(NET_SOCK_INVALID, "x", 1, 100));
    TEST_ASSERT_EQUAL_INT(NET_ERROR, net_tcp_recv(NET_SOCK_INVALID, ip, sizeof(ip), 100));
    net_close(NET_SOCK_INVALID);    /* must be harmless */
}

TEST_CASE("socket: TCP echo of 1 byte and of 1 KB", "[net_socket]")
{
    start_servers();
    uint8_t out[1024], in[1024];
    for (size_t i = 0; i < sizeof(out); i++) {
        out[i] = (uint8_t)(i * 31 + 7);
    }

    net_sock_t s = net_tcp_connect(LOOPBACK, ECHO_PORT, 2000);
    TEST_ASSERT_NOT_EQUAL_MESSAGE(NET_SOCK_INVALID, s, net_last_error());

    TEST_ASSERT_TRUE(net_tcp_send(s, out, 1, 1000));
    TEST_ASSERT_TRUE(net_tcp_recv_all(s, in, 1, 1000));
    TEST_ASSERT_EQUAL_UINT8(out[0], in[0]);

    TEST_ASSERT_TRUE(net_tcp_send(s, out, sizeof(out), 1000));
    TEST_ASSERT_TRUE(net_tcp_recv_all(s, in, sizeof(in), 2000));
    TEST_ASSERT_EQUAL_UINT8_ARRAY(out, in, sizeof(out));
    net_close(s);
}

TEST_CASE("socket: TCP echo of 64 KB keeps every byte", "[net_socket]")
{
    start_servers();
    enum { CHUNK = 1024, CHUNKS = 64 };
    uint8_t *out = malloc(CHUNK), *in = malloc(CHUNK);
    TEST_ASSERT_NOT_NULL(out);
    TEST_ASSERT_NOT_NULL(in);

    net_sock_t s = net_tcp_connect(LOOPBACK, ECHO_PORT, 2000);
    TEST_ASSERT_NOT_EQUAL(NET_SOCK_INVALID, s);
    bool same = true;
    for (int c = 0; c < CHUNKS && same; c++) {
        for (int i = 0; i < CHUNK; i++) {
            out[i] = (uint8_t)(c * 13 + i);
        }
        same = net_tcp_send(s, out, CHUNK, 3000) && net_tcp_recv_all(s, in, CHUNK, 3000) &&
               memcmp(out, in, CHUNK) == 0;
    }
    net_close(s);
    free(out);
    free(in);
    TEST_ASSERT_TRUE_MESSAGE(same, "data lost or changed");
}

TEST_CASE("socket: a closed port is reported as connection refused", "[net_socket]")
{
    start_servers();
    uint64_t start = osal_time_ms();
    TEST_ASSERT_EQUAL_INT(NET_SOCK_INVALID, net_tcp_connect(LOOPBACK, UNUSED_PORT, 3000));
    TEST_ASSERT_EQUAL_STRING("connection refused", net_last_error());
    TEST_ASSERT_LESS_THAN_UINT32(1000, (uint32_t)(osal_time_ms() - start));    /* no waiting for the timeout */
}

TEST_CASE("socket: receive times out when nothing arrives", "[net_socket]")
{
    start_servers();
    uint8_t byte;
    net_sock_t s = net_tcp_connect(LOOPBACK, ECHO_PORT, 2000);
    TEST_ASSERT_NOT_EQUAL(NET_SOCK_INVALID, s);

    uint64_t start = osal_time_ms();
    TEST_ASSERT_EQUAL_INT(NET_TIMEOUT, net_tcp_recv(s, &byte, 1, 200));
    TEST_ASSERT_UINT32_WITHIN(40, 200, (uint32_t)(osal_time_ms() - start));

    /* The socket still works after a timeout. */
    TEST_ASSERT_TRUE(net_tcp_send(s, "k", 1, 1000));
    TEST_ASSERT_EQUAL_INT(1, net_tcp_recv(s, &byte, 1, 1000));
    TEST_ASSERT_EQUAL_UINT8('k', byte);
    net_close(s);
}

TEST_CASE("socket: sending without waiting stops when there is no room", "[net_socket]")
{
    start_servers();
    uint8_t buf[1024];      /* with smaller pieces lwIP loses some: it keeps 6 unread ones for a socket */
    size_t sent = 0, got = 0;
    int n;
    net_sock_t s = net_tcp_connect(LOOPBACK, ECHO_PORT, 2000);
    TEST_ASSERT_NOT_EQUAL(NET_SOCK_INVALID, s);
    TEST_ASSERT_EQUAL_INT(NET_WRITABLE, net_wait(s, NET_READABLE | NET_WRITABLE, 1000));

    /* The echo is not read, so sooner or later everything on the way is full. */
    do {
        for (size_t i = 0; i < sizeof(buf); i++) {
            buf[i] = (uint8_t)((sent + i) * 31);
        }
        n = net_tcp_send_some(s, buf, sizeof(buf));
        sent += (n > 0) ? (size_t)n : 0;
    } while (n > 0 || (n == 0 && net_wait(s, NET_WRITABLE, 500) == NET_WRITABLE));
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, n, net_last_error());
    printf("no more room after %u bytes\n", (unsigned)sent);

    /* All of it comes back, in order. */
    while (got < sent) {
        n = net_tcp_recv(s, buf, sizeof(buf), 2000);
        TEST_ASSERT_GREATER_THAN_INT_MESSAGE(0, n, net_last_error());
        for (int i = 0; i < n; i++) {
            TEST_ASSERT_EQUAL_HEX8((uint8_t)((got + (size_t)i) * 31), buf[i]);
        }
        got += (size_t)n;
    }
    TEST_ASSERT_EQUAL_UINT32(sent, got);
    TEST_ASSERT_EQUAL_INT(NET_WRITABLE, net_wait(s, NET_WRITABLE, 1000));
    TEST_ASSERT_EQUAL_INT_MESSAGE(-1, net_wait(s, 0, 100), "waits for nothing");
    net_close(s);
}

static void call_late_task(void *arg)
{
    (void)arg;
    osal_sleep_ms(200);
    net_sock_t s = net_tcp_connect(LOOPBACK, LATE_PORT, 2000);
    osal_sleep_ms(200);
    net_tcp_send(s, "L", 1, 1000);
    net_close(s);
}

TEST_CASE("socket: a timeout may be as long as a number can say", "[net_socket]")
{
    start_servers();
    uint8_t byte = 0;
    net_sock_t listener = net_tcp_listen(LATE_PORT, 1);
    TEST_ASSERT_NOT_EQUAL(NET_SOCK_INVALID, listener);
    TEST_ASSERT_NOT_NULL(osal_task_create("t_late", call_late_task, NULL, 3072, 5, OSAL_CORE_ANY));
    net_sock_t conn = net_tcp_accept(listener, NULL, 0, OSAL_WAIT_FOREVER);
    TEST_ASSERT_NOT_EQUAL_MESSAGE(NET_SOCK_INVALID, conn, net_last_error());
    int n = net_tcp_recv(conn, &byte, 1, (uint32_t)INT32_MAX + 1);
    net_close(conn);
    net_close(listener);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, n, net_last_error());
    TEST_ASSERT_EQUAL_UINT8('L', byte);
}

TEST_CASE("socket: the other side closing is seen as NET_CLOSED", "[net_socket]")
{
    start_servers();
    uint8_t buf[8];
    net_sock_t s = net_tcp_connect(LOOPBACK, CLOSE_PORT, 2000);
    TEST_ASSERT_NOT_EQUAL(NET_SOCK_INVALID, s);
    TEST_ASSERT_EQUAL_INT(NET_CLOSED, net_tcp_recv(s, buf, sizeof(buf), 2000));
    TEST_ASSERT_FALSE(net_tcp_recv_all(s, buf, sizeof(buf), 500));
    net_close(s);
}

/* TCP remembers a closed connection for 2 x CONFIG_LWIP_TCP_MSL (about 100 bytes
 * each) before freeing it. The test build sets that to 2 s; wait it out. */
#define SETTLE_MS  3000

TEST_CASE("socket: 20 connect and close cycles do not leak memory", "[net_socket]")
{
    start_servers();
    uint8_t byte = 'x';

    /* One warm-up cycle, so one-time allocations are not counted. */
    net_sock_t s = net_tcp_connect(LOOPBACK, ECHO_PORT, 2000);
    TEST_ASSERT_NOT_EQUAL(NET_SOCK_INVALID, s);
    net_close(s);
    osal_sleep_ms(SETTLE_MS);
    size_t before = heap_caps_get_free_size(MALLOC_CAP_8BIT);

    for (int i = 0; i < 20; i++) {
        s = net_tcp_connect(LOOPBACK, ECHO_PORT, 2000);
        TEST_ASSERT_NOT_EQUAL_MESSAGE(NET_SOCK_INVALID, s, net_last_error());
        TEST_ASSERT_TRUE(net_tcp_send(s, &byte, 1, 1000));
        TEST_ASSERT_TRUE(net_tcp_recv_all(s, &byte, 1, 1000));
        net_close(s);
    }
    osal_sleep_ms(SETTLE_MS);
    size_t after = heap_caps_get_free_size(MALLOC_CAP_8BIT);
    printf("heap before %u, after %u\n", (unsigned)before, (unsigned)after);
    TEST_ASSERT_INT_WITHIN(1024, (int)before, (int)after);
}

TEST_CASE("socket: accept reports the caller and times out when nobody calls", "[net_socket]")
{
    start_servers();
    char peer[NET_IP_TEXT_LEN] = "";
    net_sock_t listener = net_tcp_listen(7810, 1);
    TEST_ASSERT_NOT_EQUAL_MESSAGE(NET_SOCK_INVALID, listener, net_last_error());

    uint64_t start = osal_time_ms();
    TEST_ASSERT_EQUAL_INT(NET_SOCK_INVALID, net_tcp_accept(listener, peer, sizeof(peer), 200));
    TEST_ASSERT_EQUAL_STRING("timed out", net_last_error());
    TEST_ASSERT_UINT32_WITHIN(40, 200, (uint32_t)(osal_time_ms() - start));

    net_sock_t client = net_tcp_connect(LOOPBACK, 7810, 2000);
    TEST_ASSERT_NOT_EQUAL(NET_SOCK_INVALID, client);
    net_sock_t conn = net_tcp_accept(listener, peer, sizeof(peer), 2000);
    TEST_ASSERT_NOT_EQUAL(NET_SOCK_INVALID, conn);
    TEST_ASSERT_EQUAL_STRING("127.0.0.1", peer);

    /* A second listener on the same port is refused. */
    TEST_ASSERT_EQUAL_INT(NET_SOCK_INVALID, net_tcp_listen(7810, 1));

    net_close(conn);
    net_close(client);
    net_close(listener);
}

TEST_CASE("socket: UDP datagram echo, sender address and timeout", "[net_socket]")
{
    start_servers();
    char out[64], in[128], from[NET_IP_TEXT_LEN] = "";
    uint16_t from_port = 0;

    size_t before = heap_caps_get_free_size(MALLOC_CAP_8BIT);
    net_sock_t s = net_udp_open(0);
    TEST_ASSERT_NOT_EQUAL_MESSAGE(NET_SOCK_INVALID, s, net_last_error());
    printf("an open UDP socket uses %d bytes of heap\n",
           (int)before - (int)heap_caps_get_free_size(MALLOC_CAP_8BIT));

    for (int i = 0; i < 5; i++) {
        int len = snprintf(out, sizeof(out), "datagram number %d", i);
        TEST_ASSERT_TRUE(net_udp_send_to(s, LOOPBACK, ECHO_PORT, out, (size_t)len));
        TEST_ASSERT_EQUAL_INT(len, net_udp_recv_from(s, in, sizeof(in), from, sizeof(from), &from_port, 1000));
        TEST_ASSERT_EQUAL_MEMORY(out, in, (size_t)len);
        TEST_ASSERT_EQUAL_STRING("127.0.0.1", from);
        TEST_ASSERT_EQUAL_UINT16(ECHO_PORT, from_port);
    }

    uint64_t start = osal_time_ms();
    TEST_ASSERT_EQUAL_INT(NET_TIMEOUT, net_udp_recv_from(s, in, sizeof(in), NULL, 0, NULL, 200));
    TEST_ASSERT_UINT32_WITHIN(40, 200, (uint32_t)(osal_time_ms() - start));
    net_close(s);
}

TEST_CASE("socket: a full-size UDP datagram (1472 bytes) arrives whole", "[net_socket]")
{
    start_servers();
    static uint8_t out[1472], in[1500];
    for (size_t i = 0; i < sizeof(out); i++) {
        out[i] = (uint8_t)(i * 3);
    }
    net_sock_t s = net_udp_open(0);
    TEST_ASSERT_NOT_EQUAL(NET_SOCK_INVALID, s);
    TEST_ASSERT_TRUE(net_udp_send_to(s, LOOPBACK, ECHO_PORT, out, sizeof(out)));
    TEST_ASSERT_EQUAL_INT(sizeof(out), net_udp_recv_from(s, in, sizeof(in), NULL, 0, NULL, 1000));
    TEST_ASSERT_EQUAL_UINT8_ARRAY(out, in, sizeof(out));
    net_close(s);
}

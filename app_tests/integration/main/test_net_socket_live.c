/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/* net_socket against a real network: test servers on the computer
 * (tools/echo_server.py) and public DNS. Wi-Fi is already connected. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "net_socket.h"
#include "osal.h"
#include "storage.h"
#include "unity.h"

static char s_host[NET_IP_TEXT_LEN + 48];
static uint16_t s_port;     /* +0 echo (TCP, UDP), +1 closes at once, +2 discard and count, +3 unused */

static void need_host(void)
{
    if (s_port == 0) {
        TEST_ASSERT_TRUE_MESSAGE(storage_kv_get("test.host", s_host, sizeof(s_host)),
                                 "setting test.host missing; run through ./run.sh integration");
        s_port = (uint16_t)storage_kv_get_int("test.port", 7777);
    }
}

TEST_CASE("live: DNS resolves a public name", "[live]")
{
    char ip[NET_IP_TEXT_LEN];
    uint64_t start = osal_time_ms();
    TEST_ASSERT_TRUE_MESSAGE(net_resolve("example.com", ip, sizeof(ip)), net_last_error());
    printf("example.com is %s (%u ms)\n", ip, (unsigned)(osal_time_ms() - start));
    TEST_ASSERT_NOT_EQUAL(0, strcmp(ip, "0.0.0.0"));
}

TEST_CASE("live: DNS reports an unknown name", "[live]")
{
    char ip[NET_IP_TEXT_LEN];
    TEST_ASSERT_FALSE(net_resolve("no-such-host.invalid", ip, sizeof(ip)));
    TEST_ASSERT_EQUAL_STRING("host not found", net_last_error());
}

TEST_CASE("live: TCP echo with the computer, 1 KB and 64 KB", "[live]")
{
    need_host();
    enum { CHUNK = 1024, CHUNKS = 64 };
    uint8_t *out = malloc(CHUNK), *in = malloc(CHUNK);
    TEST_ASSERT_NOT_NULL(out);
    TEST_ASSERT_NOT_NULL(in);

    net_sock_t s = net_tcp_connect(s_host, s_port, 5000);
    TEST_ASSERT_NOT_EQUAL_MESSAGE(NET_SOCK_INVALID, s, net_last_error());

    bool same = true;
    uint64_t start = osal_time_ms();
    for (int c = 0; c < CHUNKS && same; c++) {
        for (int i = 0; i < CHUNK; i++) {
            out[i] = (uint8_t)(c * 13 + i);
        }
        bool sent = net_tcp_send(s, out, CHUNK, 5000);
        bool got = sent && net_tcp_recv_all(s, in, CHUNK, 5000);
        same = got && memcmp(out, in, CHUNK) == 0;
        if (!same) {
            printf("chunk %d: %s (%s)\n", c,
                   !sent ? "send failed" : !got ? "echo did not arrive" : "echo differs", net_last_error());
        }
    }
    printf("64 KB there and back in %u ms\n", (unsigned)(osal_time_ms() - start));
    net_close(s);
    free(out);
    free(in);
    TEST_ASSERT_TRUE_MESSAGE(same, "data lost or changed");
}

TEST_CASE("live: a closed port on the computer is refused", "[live]")
{
    need_host();
    TEST_ASSERT_EQUAL_INT(NET_SOCK_INVALID, net_tcp_connect(s_host, s_port + 3, 5000));
    printf("reported: %s\n", net_last_error());
    TEST_ASSERT_EQUAL_STRING("connection refused", net_last_error());
}

TEST_CASE("live: connecting to an address that never answers stops at the timeout", "[live]")
{
    /* 10.255.255.1 is a private address that is normally not in use. */
    uint64_t start = osal_time_ms();
    TEST_ASSERT_EQUAL_INT(NET_SOCK_INVALID, net_tcp_connect("10.255.255.1", 80, 2000));
    uint32_t elapsed = (uint32_t)(osal_time_ms() - start);
    printf("gave up after %u ms: %s\n", (unsigned)elapsed, net_last_error());
    TEST_ASSERT_LESS_THAN_UINT32(2500, elapsed);
}

TEST_CASE("live: the server closing the connection is seen", "[live]")
{
    need_host();
    uint8_t buf[8];
    net_sock_t s = net_tcp_connect(s_host, s_port + 1, 5000);
    TEST_ASSERT_NOT_EQUAL_MESSAGE(NET_SOCK_INVALID, s, net_last_error());
    TEST_ASSERT_EQUAL_INT(NET_CLOSED, net_tcp_recv(s, buf, sizeof(buf), 3000));
    net_close(s);
}

TEST_CASE("live: UDP echo with the computer", "[live]")
{
    need_host();
    char out[48], in[64], from[NET_IP_TEXT_LEN];
    int echoed = 0;
    net_sock_t s = net_udp_open(0);
    TEST_ASSERT_NOT_EQUAL(NET_SOCK_INVALID, s);

    for (int i = 0; i < 10; i++) {
        int len = snprintf(out, sizeof(out), "datagram %d", i);
        TEST_ASSERT_TRUE_MESSAGE(net_udp_send_to(s, s_host, s_port, out, (size_t)len), net_last_error());
        if (net_udp_recv_from(s, in, sizeof(in), from, sizeof(from), NULL, 1000) == len &&
            memcmp(out, in, (size_t)len) == 0) {
            echoed++;
        }
    }
    net_close(s);
    printf("%d of 10 datagrams echoed\n", echoed);
    TEST_ASSERT_GREATER_OR_EQUAL_INT(8, echoed);    /* UDP may lose a few */
}

TEST_CASE("live: TCP upload speed, 1 MB", "[live]")
{
    need_host();
    enum { CHUNK = 4096, TOTAL = 1024 * 1024 };
    char reply[16] = { 0 };
    uint8_t *chunk = malloc(CHUNK);
    TEST_ASSERT_NOT_NULL(chunk);
    memset(chunk, 0xA5, CHUNK);

    net_sock_t s = net_tcp_connect(s_host, s_port + 2, 5000);
    TEST_ASSERT_NOT_EQUAL_MESSAGE(NET_SOCK_INVALID, s, net_last_error());

    bool ok = true;
    uint64_t start = osal_time_ms();
    for (int sent = 0; sent < TOTAL && ok; sent += CHUNK) {
        ok = net_tcp_send(s, chunk, CHUNK, 10000);
    }
    uint32_t ms = (uint32_t)(osal_time_ms() - start);
    free(chunk);
    TEST_ASSERT_TRUE_MESSAGE(ok, net_last_error());

    /* Closing our sending side makes the server reply with its byte count. */
    TEST_ASSERT_TRUE(net_tcp_finish_sending(s));
    int n = net_tcp_recv(s, reply, sizeof(reply) - 1, 10000);
    net_close(s);
    TEST_ASSERT_GREATER_THAN_INT(0, n);
    TEST_ASSERT_EQUAL_INT(TOTAL, atoi(reply));

    printf("1 MB in %u ms = %u KB/s = %u.%u Mbit/s\n", (unsigned)ms,
           (unsigned)(TOTAL / 1024 * 1000 / ms),
           (unsigned)(TOTAL * 8ULL / ms / 1000), (unsigned)(TOTAL * 8ULL / ms % 1000 / 100));
}

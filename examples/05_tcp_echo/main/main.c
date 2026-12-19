/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/*
 * 05_tcp_echo - talk to a server on your computer over TCP and UDP.
 *
 * Every second: send a numbered line over TCP, check that the same line
 * comes back, and print how long the round trip took. Then the same with
 * one UDP datagram. If the server goes away, keep trying to reconnect.
 *
 * The server address is the setting "echo.host" (and "echo.port", 7777
 * if not set). Store it with:   ./run.sh 05_tcp_echo set-host
 * Run the server with:          ./run.sh 05_tcp_echo echo-server
 */
#include <stdio.h>
#include <string.h>

#include "diag.h"
#include "net_provision.h"
#include "net_socket.h"
#include "net_wifi.h"
#include "osal.h"
#include "storage.h"

#define TIMEOUT_MS  3000

static char s_host[64];
static uint16_t s_port;

/* One TCP round trip on an open connection. */
static bool tcp_round_trip(net_sock_t sock, uint32_t seq)
{
    char sent[48], got[48];
    int len = snprintf(sent, sizeof(sent), "hello %u over TCP\n", (unsigned)seq);

    uint64_t start = osal_time_ms();
    if (!net_tcp_send(sock, sent, (size_t)len, TIMEOUT_MS) ||
        !net_tcp_recv_all(sock, got, (size_t)len, TIMEOUT_MS)) {
        printf("TCP: %s\n", net_last_error());
        return false;
    }
    printf("TCP #%u: %s in %u ms\n", (unsigned)seq,
           memcmp(sent, got, (size_t)len) == 0 ? "echo ok" : "ECHO DIFFERS", (unsigned)(osal_time_ms() - start));
    return true;
}

/* One UDP round trip. A lost datagram is normal for UDP and only reported. */
static void udp_round_trip(net_sock_t sock, uint32_t seq)
{
    char sent[48], got[48];
    int len = snprintf(sent, sizeof(sent), "hello %u over UDP", (unsigned)seq);

    uint64_t start = osal_time_ms();
    if (!net_udp_send_to(sock, s_host, s_port, sent, (size_t)len)) {
        printf("UDP: %s\n", net_last_error());
        return;
    }
    int n = net_udp_recv_from(sock, got, sizeof(got), NULL, 0, NULL, 1000);
    if (n == len && memcmp(sent, got, (size_t)len) == 0) {
        printf("UDP #%u: echo ok in %u ms\n", (unsigned)seq, (unsigned)(osal_time_ms() - start));
    } else {
        printf("UDP #%u: no echo (%s)\n", (unsigned)seq, n == NET_TIMEOUT ? "lost or server not running" : "wrong reply");
    }
}

void app_main(void)
{
    if (!storage_mount()) {
        printf("storage: mount failed\n");
        return;
    }
    net_provision_serial(3000);

    if (!storage_kv_get("echo.host", s_host, sizeof(s_host))) {
        printf("No server address stored. Run: ./run.sh 05_tcp_echo set-host\n");
        return;
    }
    s_port = (uint16_t)storage_kv_get_int("echo.port", 7777);

    if (!net_wifi_connect(30000)) {
        printf("Wi-Fi: %s\n", net_wifi_last_error());
        return;
    }
    printf("Wi-Fi connected. Echo server: %s port %u\n", s_host, s_port);

    net_sock_t udp = net_udp_open(0);
    uint32_t seq = 0;
    for (;;) {
        net_sock_t tcp = net_tcp_connect(s_host, s_port, TIMEOUT_MS);
        if (tcp == NET_SOCK_INVALID) {
            printf("TCP connect to %s:%u failed: %s. Is the echo server running? Retrying in 3 s\n",
                   s_host, s_port, net_last_error());
            osal_sleep_ms(3000);
            continue;
        }
        printf("TCP connected\n");
        while (tcp_round_trip(tcp, ++seq)) {
            udp_round_trip(udp, seq);
            if (seq % 10 == 0) {
                diag_print();
            }
            osal_sleep_ms(1000);
        }
        net_close(tcp);
        printf("TCP connection lost, reconnecting\n");
        osal_sleep_ms(1000);
    }
}

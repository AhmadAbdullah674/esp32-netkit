/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/*
 * 13_ws_h2 - three WebSockets on one TCP connection.
 *
 * The board asks the server for an HTTP/2 connection and opens three
 * WebSockets on it. One task serves all three: every 2 seconds it sends a
 * message on each and prints the echoes. If the server does not offer
 * WebSockets over HTTP/2, the board opens a connection for each WebSocket
 * instead. Sending, receiving and closing are the same either way.
 *
 * The server is on your computer. Its address is the setting "echo.host"
 * (and "ws.port", 7786 if not set):
 *     ./run.sh 13_ws_h2 set-host       store this computer's address
 *     ./run.sh 13_ws_h2 h2-server      run the server
 */
#include <stdio.h>
#include <string.h>

#include "diag.h"
#include "net_provision.h"
#include "net_socket.h"
#include "net_time.h"
#include "net_tls.h"
#include "net_wifi.h"
#include "net_ws.h"
#include "net_ws_h2.h"
#include "osal.h"
#include "storage.h"

enum { COUNT = 3 };

/* The kit's test root certificate (certs/root_ca.pem), built into the app. */
extern const char root_ca_pem[] asm("_binary_root_ca_pem_start");

static ws_h2_t *s_shared;       /* NULL: each WebSocket has its own connection */
static ws_t *s_ws[COUNT];

static void close_all(void)
{
    for (int i = 0; i < COUNT; i++) {
        ws_close(s_ws[i]);
        s_ws[i] = NULL;
    }
    ws_h2_close(s_shared);
    s_shared = NULL;
}

static bool open_all(const char *url)
{
    uint64_t start = osal_time_ms();
    s_shared = ws_h2_open(url, 10000);
    if (s_shared == NULL) {
        printf("No shared connection: %s. Trying one for each\n", net_last_error());
    }
    for (int i = 0; i < COUNT; i++) {
        s_ws[i] = (s_shared != NULL) ? ws_h2_connect(s_shared, "/ws", NULL) : ws_connect(url, NULL, 10000);
        if (s_ws[i] == NULL) {
            printf("WebSocket %d: %s. Is the server running?\n", i, net_last_error());
            close_all();
            return false;
        }
    }
    printf("%d WebSockets on %d connection(s), open after %u ms\n", COUNT, net_tls_open_count(),
           (unsigned)(osal_time_ms() - start));
    return true;
}

/* Send a message on each WebSocket and print what comes back. */
static bool talk(unsigned round)
{
    char text[64];
    ws_msg_t msg;
    for (int i = 0; i < COUNT; i++) {
        snprintf(text, sizeof(text), "message %u on WebSocket %d", round, i);
        if (!ws_send_text(s_ws[i], text)) {
            return false;
        }
    }
    int missing = COUNT;
    uint64_t until = osal_time_ms() + 2000;
    while (missing > 0 && osal_time_ms() < until) {
        if (s_shared != NULL) {
            ws_h2_wait(s_shared, s_ws, COUNT, 500);     /* until any of them has something */
        }
        for (int i = 0; i < COUNT; i++) {
            int n = ws_recv(s_ws[i], text, sizeof(text) - 1, &msg, s_shared != NULL ? 0 : 100);
            if (n == WS_CLOSED || n == WS_ERROR) {
                return false;
            }
            if (n >= 0) {
                text[n] = '\0';
                printf("  %d: \"%s\"\n", i, text);
                missing--;
            }
        }
    }
    return true;
}

void app_main(void)
{
    char host[64], url[96];

    if (!storage_mount()) {
        printf("storage: mount failed\n");
        return;
    }
    net_provision_serial(3000);
    if (!storage_kv_get("echo.host", host, sizeof(host))) {
        printf("No server address stored. Run: ./run.sh 13_ws_h2 set-host\n");
        return;
    }
    snprintf(url, sizeof(url), "wss://%s:%d/ws", host, (int)storage_kv_get_int("ws.port", 7786));
    if (!net_wifi_connect(30000)) {
        printf("Wi-Fi: %s\n", net_wifi_last_error());
        return;
    }
    /* TLS checks the server's certificate against this root, and its dates
     * against the clock. */
    if (!net_tls_set_ca_pem(root_ca_pem) || !net_time_sync(15000)) {
        printf("Root certificate or clock: %s\n", net_last_error());
        return;
    }

    for (;;) {
        if (open_all(url)) {
            diag_print();
            for (unsigned round = 1; talk(round); round++) {
                osal_sleep_ms(2000);
            }
            printf("Connection lost: %s\n", net_last_error());
            close_all();
        }
        osal_sleep_ms(3000);
    }
}

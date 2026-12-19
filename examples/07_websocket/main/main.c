/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/*
 * 07_websocket - keep a WebSocket open to a server on your computer.
 *
 * A WebSocket stays open, and either side may send a message at any time.
 * Every 2 seconds the board sends a text message and a binary one; the
 * server sends each back. Every fifth round it asks the server for a
 * message of the server's own. If the connection ends, the board connects
 * again.
 *
 * The server is tools/test_server.py on your computer:
 *     ./run.sh 07_websocket test-server    run it (this also makes the test certificates)
 *     ./run.sh 07_websocket set-host       store this computer's address (setting test.host)
 *     ./run.sh 07_websocket put-file certs/root_ca.pem certs/root_ca.pem
 *                                          the root certificate the board is to trust
 *
 * The address is wss://<test.host>:7782/ws: encrypted. For a connection
 * that is not, use ws://<test.host>:7781/ws in app_main().
 */
#include <stdio.h>
#include <string.h>

#include "diag.h"
#include "net_provision.h"
#include "net_socket.h"
#include "net_time.h"
#include "net_wifi.h"
#include "net_ws.h"
#include "osal.h"
#include "storage.h"

/* Send a pair of messages, then take in what arrives for 2 seconds; repeat
 * until the connection ends. */
static void talk(ws_t *ws)
{
    char text[64], buf[256];
    uint8_t data[200];
    ws_msg_t msg;

    for (unsigned round = 1;; round++) {
        snprintf(text, sizeof(text), "hello %u from the board", round);
        memset(data, (int)round, sizeof(data));
        if (!ws_send_text(ws, round % 5 == 0 ? "ping-me" : text) ||
            !ws_send_binary(ws, data, sizeof(data))) {
            printf("send failed: %s\n", net_last_error());
            return;
        }
        uint64_t until = osal_time_ms() + 2000;
        for (uint64_t now; (now = osal_time_ms()) < until;) {
            int n = ws_recv(ws, buf, sizeof(buf) - 1, &msg, (uint32_t)(until - now));
            if (n == WS_CLOSED) {
                printf("the server closed the connection (code %d)\n", ws_close_code(ws));
                return;
            }
            if (n == WS_ERROR) {
                printf("connection lost: %s\n", net_last_error());
                return;
            }
            if (n >= 0 && msg.type == WS_TEXT) {
                buf[n] = '\0';
                printf("text: \"%s\"\n", buf);
            } else if (n >= 0) {
                bool same = n == (int)sizeof(data) && memcmp(buf, data, sizeof(data)) == 0;
                printf("binary: %d bytes, %s\n", n, same ? "the same as sent" : "not what was sent");
            }
        }
        if (round % 10 == 0) {
            diag_print();
        }
    }
}

void app_main(void)
{
    char host[64], url[96];

    if (!storage_mount()) {
        printf("storage: mount failed\n");
        return;
    }
    net_provision_serial(3000);

    if (!storage_kv_get("test.host", host, sizeof(host))) {
        printf("No server address stored. Run: ./run.sh 07_websocket set-host\n");
        return;
    }
    snprintf(url, sizeof(url), "wss://%s:7782/ws", host);
    if (!net_wifi_connect(30000)) {
        printf("Wi-Fi: %s\n", net_wifi_last_error());
        return;
    }
    /* wss:// checks the dates in a certificate, so the clock must be right. */
    if (!net_time_sync(10000)) {
        printf("The clock could not be set (no internet?). wss:// will be refused.\n");
    }
    printf("Wi-Fi connected.\n");

    for (;;) {
        uint64_t start = osal_time_ms();
        ws_t *ws = ws_connect(url, NULL, 10000);
        if (ws == NULL) {
            printf("connecting to %s failed: %s. Is the test server running? Retrying in 3 s\n",
                   url, net_last_error());
            osal_sleep_ms(3000);
            continue;
        }
        printf("WebSocket open to %s in %u ms\n", url, (unsigned)(osal_time_ms() - start));
        talk(ws);
        ws_close(ws);
        osal_sleep_ms(1000);
    }
}

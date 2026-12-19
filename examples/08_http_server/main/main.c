/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/*
 * 08_http_server - the board as a web server.
 *
 *   GET  /         a page for a browser; it shows the board's status live
 *   GET  /status   one line of status
 *   POST /note     store the request body as a note (it survives a reset)
 *   GET  /note     the stored note
 *   GET  /ws       WebSocket: the status every second; what you send comes back
 *
 * Open http://<address the board prints>/ in a browser, or use curl.
 * With a certificate and key on the board (see the README) the same is
 * served over https:// as well.
 */
#include <stdio.h>

#include "diag.h"
#include "net_http_server.h"
#include "net_provision.h"
#include "net_socket.h"
#include "net_wifi.h"
#include "osal.h"
#include "storage.h"

static http_server_t *s_server, *s_tls_server;

static const char PAGE[] =
    "<!doctype html><title>ESP32</title><h1>Hello from the board</h1>\n"
    "<pre id=out>connecting...</pre><input id=msg placeholder='type, then press Enter'>\n"
    "<script>\n"
    "var out = document.getElementById('out');\n"
    "var ws = new WebSocket((location.protocol == 'https:' ? 'wss://' : 'ws://') + location.host + '/ws');\n"
    "ws.onmessage = function (e) { out.textContent = e.data; };\n"
    "ws.onclose = function () { out.textContent = 'connection closed'; };\n"
    "document.getElementById('msg').onchange = function () { ws.send(this.value); this.value = ''; };\n"
    "</script>\n";

static void status_line(char *line, size_t cap)
{
    net_wifi_info_t wifi = { 0 };
    net_wifi_get_info(&wifi);
    snprintf(line, cap, "up %u s, Wi-Fi signal %d dBm, connections open: %d\n",
             (unsigned)(osal_time_ms() / 1000), wifi.rssi,
             http_server_connection_count(s_server) + http_server_connection_count(s_tls_server));
}

static void on_page(http_req_t *req, void *arg)
{
    http_reply(req, 200, "text/html", PAGE, sizeof(PAGE) - 1);
}

static void on_status(http_req_t *req, void *arg)
{
    char line[96];
    status_line(line, sizeof(line));
    http_reply_text(req, 200, line);
}

static void on_note_get(http_req_t *req, void *arg)
{
    char note[128] = "(no note yet)";
    storage_kv_get("note", note, sizeof(note));
    http_reply_text(req, 200, note);
}

static void on_note_post(http_req_t *req, void *arg)
{
    char note[128];
    if (http_req_read_all(req, note, sizeof(note)) < 0 || !storage_kv_set("note", note)) {
        http_reply_text(req, 400, "not stored: a note may have up to 127 characters\n");
        return;
    }
    printf("note stored: \"%s\"\n", note);
    http_reply_text(req, 200, "saved\n");
}

/* A handler may run for as long as its connection lives: this one does. */
static void on_ws(http_req_t *req, void *arg)
{
    char buf[96], line[128];
    ws_msg_t msg;
    ws_t *ws = http_req_websocket(req);
    while (ws != NULL && !http_req_stopping(req)) {
        int n = ws_recv(ws, buf, sizeof(buf) - 1, &msg, 1000);
        if (n == WS_TIMEOUT) {
            status_line(line, sizeof(line));        /* a quiet second: send the status */
        } else if (n >= 0) {
            buf[n] = '\0';
            printf("WebSocket message: \"%s\"\n", buf);
            snprintf(line, sizeof(line), "the board received: %s\n", buf);
        }
        if ((n < 0 && n != WS_TIMEOUT) || !ws_send_text(ws, line)) {
            break;                                  /* closed by the client, or lost */
        }
    }
}

static const http_route_t ROUTES[] = {
    { "GET",  "/",       on_page,      NULL },
    { "GET",  "/status", on_status,    NULL },
    { "GET",  "/note",   on_note_get,  NULL },
    { "POST", "/note",   on_note_post, NULL },
    { "GET",  "/ws",     on_ws,        NULL },
};

void app_main(void)
{
    if (!storage_mount()) {
        printf("storage: mount failed\n");
        return;
    }
    net_provision_serial(3000);
    if (!net_wifi_connect(30000)) {
        printf("Wi-Fi: %s\n", net_wifi_last_error());
        return;
    }
    net_wifi_info_t wifi = { 0 };
    net_wifi_get_info(&wifi);

    http_server_config_t config = { .routes = ROUTES, .route_count = sizeof(ROUTES) / sizeof(ROUTES[0]) };
    s_server = http_server_start(&config);
    if (s_server == NULL) {
        printf("server: %s\n", net_last_error());
        return;
    }
    printf("Serving on http://%s/\n", wifi.ip);

    /* The same over https://, if this board has a certificate and its key. */
    if (storage_exists(STORAGE_PATH_SERVER_CERT) && storage_exists(STORAGE_PATH_SERVER_KEY)) {
        config.tls = true;
        s_tls_server = http_server_start(&config);
        if (s_tls_server != NULL) {
            printf("Serving on https://%s/ as well\n", wifi.ip);
        } else {
            printf("https: %s\n", net_last_error());
        }
    }
    for (;;) {
        osal_sleep_ms(30000);
        diag_print();
        printf("least stack a connection had left: %u bytes\n", (unsigned)http_server_stack_free(s_server));
    }
}

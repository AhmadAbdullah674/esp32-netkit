/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/*
 * 09_http2 - HTTP/2 requests over TLS to a server on your computer.
 *
 * First one GET with a single call. Then a client object: every 5 seconds
 * a POST and a GET on the same connection, with a header and a trailer of
 * the replies. If the server goes away, the next request connects again.
 *
 * The server address is the setting "echo.host" (and "h2.port", 7786 if
 * not set). Store it with:   ./run.sh 09_http2 set-host
 * Run the server with:       ./run.sh 09_http2 h2-server
 */
#include <stdio.h>
#include <string.h>

#include "diag.h"
#include "net_http2.h"
#include "net_provision.h"
#include "net_socket.h"
#include "net_time.h"
#include "net_tls.h"
#include "net_wifi.h"
#include "osal.h"
#include "storage.h"

/* The kit's test root certificate (certs/root_ca.pem), built into the app.
 * The test server's certificate is signed by it. */
extern const char root_ca_pem[] asm("_binary_root_ca_pem_start");

/* A POST and a GET on the open connection. */
static bool round_trip(http2_client_t *c, uint32_t seq)
{
    char text[32], body[128], value[32] = "?";
    http_response_t resp;
    int len = snprintf(text, sizeof(text), "{\"seq\": %u}", (unsigned)seq);

    uint64_t start = osal_time_ms();
    const http_request_t post = {
        .url = "/echo", .content_type = "application/json", .body = text, .body_len = (size_t)len,
    };
    if (!http2_client_request(c, &post, &resp) || http2_client_read_all(c, body, sizeof(body)) < 0) {
        return false;
    }
    http2_client_header(c, "content-type", value, sizeof(value));
    printf("POST /echo #%u: status %d, %s, body %s, %u ms\n", (unsigned)seq, resp.status, value, body,
           (unsigned)(osal_time_ms() - start));

    /* Trailers are headers that arrive after the body. */
    const http_request_t get = { .url = "/trailers" };
    if (!http2_client_request(c, &get, &resp) || http2_client_read_all(c, body, sizeof(body)) < 0 ||
        !http2_client_trailer(c, "x-length", value, sizeof(value))) {
        return false;
    }
    printf("GET /trailers: status %d, %ld bytes, trailer x-length: %s\n", resp.status, resp.content_length, value);
    return true;
}

void app_main(void)
{
    char host[64], url[96], body[128];
    http_response_t resp;

    if (!storage_mount()) {
        printf("storage: mount failed\n");
        return;
    }
    net_provision_serial(3000);
    if (!storage_kv_get("echo.host", host, sizeof(host))) {
        printf("No server address stored. Run: ./run.sh 09_http2 set-host\n");
        return;
    }
    snprintf(url, sizeof(url), "https://%s:%d/hello", host, (int)storage_kv_get_int("h2.port", 7786));

    if (!net_wifi_connect(30000)) {
        printf("Wi-Fi: %s\n", net_wifi_last_error());
        return;
    }
    /* TLS checks the server's certificate: against a root certificate, and
     * against today's date, so the clock must be set. */
    if (!net_tls_set_ca_pem(root_ca_pem)) {
        printf("Root certificate: %s\n", net_last_error());
        return;
    }
    if (!net_time_sync(15000)) {
        printf("No time from the internet (" NET_TIME_DEFAULT_SERVER ")\n");
        return;
    }

    /* 1. One call: connect, GET, read the body, disconnect. */
    int n = http2_get(url, body, sizeof(body), &resp);
    if (n < 0) {
        printf("GET %s failed: %s\n", url, net_last_error());
    } else {
        printf("GET %s: status %d, %d bytes: %s", url, resp.status, n, body);
    }

    /* 2. A client object: one connection for many requests. */
    http2_client_t *c = NULL;
    for (uint32_t seq = 1;; seq++) {
        if (c == NULL && (c = http2_client_open(url, 10000)) != NULL) {
            printf("HTTP/2 connection open\n");
        }
        if (c == NULL || !round_trip(c, seq)) {
            printf("Failed: %s. Is the server running? Trying again in 5 s\n", net_last_error());
        }
        if (seq % 10 == 0) {
            diag_print();
        }
        osal_sleep_ms(5000);
    }
}

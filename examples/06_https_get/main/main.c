/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/*
 * 06_https_get - fetch pages over HTTP and HTTPS.
 *
 * Every 10 seconds: get a small page over plain HTTP, the same page over
 * HTTPS, and then a larger download twice on one HTTPS connection. For
 * each it prints the status, the size and the time it took.
 *
 * The server is tools/test_server.py on your computer:
 *     ./run.sh 06_https_get test-server    run it (this also makes the test certificates)
 *     ./run.sh 06_https_get set-host       store this computer's address (setting test.host)
 *     ./run.sh 06_https_get put-file certs/root_ca.pem certs/root_ca.pem
 *                                          the root certificate the board is to trust
 */
#include <stdio.h>
#include <string.h>

#include "diag.h"
#include "net_http.h"
#include "net_provision.h"
#include "net_socket.h"
#include "net_time.h"
#include "net_wifi.h"
#include "osal.h"
#include "storage.h"

#define TIMEOUT_MS  10000

/* The short way: one call, the whole body in a buffer. */
static void get(const char *url)
{
    char body[256];
    http_response_t resp;
    uint64_t start = osal_time_ms();
    int n = http_get(url, body, sizeof(body), &resp);
    if (n < 0) {
        printf("GET %s failed: %s\n", url, net_last_error());
        return;
    }
    body[strcspn(body, "\r\n")] = '\0';         /* the first line is enough to show */
    printf("GET %s: status %d, %d bytes in %u ms: \"%s\"\n", url, resp.status, n,
           (unsigned)(osal_time_ms() - start), body);
}

/* The long way: a client object. The body is read in pieces, so it may be
 * of any size, and the connection stays open for the next request. */
static void download(const char *server, const char *url, int times)
{
    static char piece[1024];
    uint64_t start = osal_time_ms();
    http_client_t *c = http_client_open(server, TIMEOUT_MS);
    if (c == NULL) {
        printf("connecting to %s failed: %s\n", server, net_last_error());
        return;
    }
    printf("connected to %s in %u ms\n", server, (unsigned)(osal_time_ms() - start));

    const http_request_t req = { .url = url };
    http_response_t resp;
    while (times-- > 0) {
        long total = 0;
        int n = HTTP_ERROR;
        start = osal_time_ms();
        if (http_client_request(c, &req, &resp)) {
            while ((n = http_client_read(c, piece, sizeof(piece))) > 0) {
                total += n;
            }
        }
        if (n < 0) {
            printf("  %s failed: %s\n", url, net_last_error());
            break;
        }
        printf("  %s: status %d, %ld bytes in %u ms\n", url, resp.status, total,
               (unsigned)(osal_time_ms() - start));
    }
    http_client_close(c);
}

void app_main(void)
{
    char host[64], url[96], now[24];

    if (!storage_mount()) {
        printf("storage: mount failed\n");
        return;
    }
    net_provision_serial(3000);

    if (!storage_kv_get("test.host", host, sizeof(host))) {
        printf("No server address stored. Run: ./run.sh 06_https_get set-host\n");
        return;
    }
    if (!net_wifi_connect(30000)) {
        printf("Wi-Fi: %s\n", net_wifi_last_error());
        return;
    }
    /* HTTPS checks the dates in a certificate, so the clock must be right. */
    if (!net_time_sync(10000)) {
        printf("The clock could not be set (no internet?). HTTPS will be refused.\n");
    }
    net_time_text(now, sizeof(now));
    printf("Wi-Fi connected. Clock: %s\n", now);

    for (;;) {
        snprintf(url, sizeof(url), "http://%s:7781/hello", host);
        get(url);
        snprintf(url, sizeof(url), "https://%s:7782/hello", host);
        get(url);
        snprintf(url, sizeof(url), "https://%s:7782", host);
        download(url, "/big?size=100000", 2);       /* the second time needs no new connection */
        diag_print();
        osal_sleep_ms(10000);
    }
}

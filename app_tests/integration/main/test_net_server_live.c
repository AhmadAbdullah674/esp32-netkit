/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/*
 * The board as the server: http:// and ws:// on port 8080, https:// and
 * wss:// on port 8443, with the handlers of app_tests/main/test_routes.c.
 *
 * The computer is the client here. This test prints a line beginning with
 * "SERVER TEST READY"; tools/integration.py sees it, runs the checks of
 * tools/board_client.py against the board, and reports the outcome by
 * requesting /done?ok=1 (or ok=0). The details are in the computer's output.
 */
#include <stdio.h>

#include "esp_heap_caps.h"
#include "live.h"
#include "net_http_server.h"
#include "net_socket.h"
#include "net_tls.h"
#include "net_wifi.h"
#include "osal.h"
#include "test_routes.h"
#include "unity.h"

#define HTTP_PORT   8080
#define HTTPS_PORT  8443
#define WAIT_MS     180000

TEST_CASE("live: the board as HTTP, HTTPS and WebSocket server, checked from the computer", "[live]")
{
    live_need_tls();
    net_wifi_info_t info;
    TEST_ASSERT_TRUE(net_wifi_get_info(&info));

    const http_server_config_t plain = {
        .routes = test_routes, .route_count = test_route_count, .port = HTTP_PORT, .max_connections = 6,
    };
    const http_server_config_t tls = {
        .routes = test_routes, .route_count = test_route_count, .port = HTTPS_PORT, .tls = true,
    };
    size_t before = heap_caps_get_free_size(MALLOC_CAP_8BIT);
    http_server_t *http = http_server_start(&plain);
    TEST_ASSERT_NOT_NULL_MESSAGE(http, net_last_error());
    http_server_t *https = http_server_start(&tls);
    TEST_ASSERT_NOT_NULL_MESSAGE(https, net_last_error());
    printf("two idle servers use %u bytes of heap\n",
           (unsigned)(before - heap_caps_get_free_size(MALLOC_CAP_8BIT)));

    test_routes_reset();
    printf("SERVER TEST READY %s %d %d\n", info.ip, HTTP_PORT, HTTPS_PORT);
    uint64_t start = osal_time_ms();
    while (test_routes_done() == 0 && osal_time_ms() - start < WAIT_MS) {
        osal_sleep_ms(100);
    }
    int verdict = test_routes_done();
    printf("smallest free stack: http tasks %u bytes, https tasks %u bytes; lowest heap since boot %u\n",
           (unsigned)http_server_stack_free(http), (unsigned)http_server_stack_free(https),
           (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_8BIT));
    bool stopped = http_server_stop(http);
    stopped = http_server_stop(https) && stopped;

    TEST_ASSERT_TRUE_MESSAGE(stopped, "a server did not stop");
    TEST_ASSERT_NOT_EQUAL_MESSAGE(0, verdict, "the computer never reported (run through ./run.sh integration)");
    TEST_ASSERT_EQUAL_MESSAGE(1, verdict, "the computer's checks failed; see its output");
    TEST_ASSERT_EQUAL(0, net_tls_open_count());
}

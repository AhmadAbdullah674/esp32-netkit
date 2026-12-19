/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/*
 * Integration tests - the board joins Wi-Fi and talks to test servers on
 * the computer (tools/echo_server.py, tools/test_server.py) and to the
 * internet (DNS, time). In one test the roles are swapped: the board is
 * the server and the computer checks it (tools/board_client.py).
 *
 * Run with:  ./run.sh integration
 * That makes the test certificates, starts the servers, stores the
 * computer's address on the board (settings test.host and test.port)
 * through the setup prompt, and waits for the result line.
 *
 * Add tests in main/test_<name>_live.c and list the file in main/CMakeLists.txt.
 * Tests that need no computer belong in app_tests/main instead.
 */
#include <stdio.h>

#include "diag.h"
#include "net_provision.h"
#include "net_wifi.h"
#include "storage.h"
#include "unity.h"

void app_main(void)
{
    printf("\n=== integration tests ===\n");
    int failures = 1;

    if (!storage_mount()) {
        printf("storage: mount failed\n");
    } else if (!net_provision_serial(3000)) {
        printf("no Wi-Fi credentials on the board\n");
    } else if (!net_wifi_connect(30000)) {
        printf("Wi-Fi did not connect: %s\n", net_wifi_last_error());
    } else {
        UNITY_BEGIN();
        unity_run_all_tests();
        failures = UNITY_END();
        diag_print();
    }
    printf("APP_TESTS DONE: %s\n", failures == 0 ? "PASS" : "FAIL");
}

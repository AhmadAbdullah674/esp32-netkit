/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/*
 * Internet tests - the board joins Wi-Fi and talks to public web sites.
 *
 * Run with:  ./run.sh internet
 * That flashes this project, stores the root certificate of this folder
 * (root_ca.pem) on the board through the setup prompt, and waits for the
 * result line.
 *
 * The board accepts a site only if its certificate leads back to that
 * root. To test another site, get its root with
 *     tools/site_root.py HOST --out app_tests/internet/root_ca.pem
 *
 * Add tests in main/test_<name>.c and list the file in main/CMakeLists.txt.
 * Tests against servers on the computer belong in app_tests/integration.
 */
#include <stdio.h>

#include "diag.h"
#include "net_provision.h"
#include "net_time.h"
#include "net_wifi.h"
#include "storage.h"
#include "unity.h"

void app_main(void)
{
    printf("\n=== internet tests ===\n");
    int failures = 1;
    char now[24];

    if (!storage_mount()) {
        printf("storage: mount failed\n");
    } else if (!net_provision_serial(3000)) {
        printf("no Wi-Fi credentials on the board\n");
    } else if (!net_wifi_connect(30000)) {
        printf("Wi-Fi did not connect: %s\n", net_wifi_last_error());
    } else if (!net_time_sync(15000)) {
        /* HTTPS checks the dates in a certificate, so it needs the clock. */
        printf("the clock could not be set: no answer from %s (no internet?)\n", NET_TIME_DEFAULT_SERVER);
    } else {
        net_time_text(now, sizeof(now));
        printf("clock: %s\n", now);
        UNITY_BEGIN();
        unity_run_all_tests();
        failures = UNITY_END();
        diag_print();
    }
    printf("APP_TESTS DONE: %s\n", failures == 0 ? "PASS" : "FAIL");
}

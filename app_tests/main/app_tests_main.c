/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/*
 * app_tests - runs every registered Unity test on the board, once, at boot.
 *
 * Result line to look for:   N Tests 0 Failures 0 Ignored
 * followed by OK (or FAIL). "APP_TESTS DONE" marks the end for scripts.
 *
 * Add tests for a component in main/test_<component>.c and list the file
 * in main/CMakeLists.txt.
 */
#include <stdio.h>

#include "diag.h"
#include "esp_heap_caps.h"
#include "unity.h"

void app_main(void)
{
    printf("\n=== app_tests ===\n");
    UNITY_BEGIN();
    unity_run_all_tests();
    int failures = UNITY_END();

    printf("heap integrity: %s\n", heap_caps_check_integrity_all(true) ? "ok" : "CORRUPT");
    diag_print();
    printf("APP_TESTS DONE: %s\n", failures == 0 ? "PASS" : "FAIL");
}

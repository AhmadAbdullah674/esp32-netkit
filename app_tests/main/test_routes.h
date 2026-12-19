/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/* The HTTP and WebSocket handlers the tests serve from the board. Used by
 * app_tests (over 127.0.0.1) and by the integration tests (from the computer). */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "net_http_server.h"

#define TEST_HELLO  "hello from the board\n"

extern const http_route_t test_routes[];
extern const int test_route_count;

/* Byte i of the test pattern (the same as pattern() in tools/test_server.py). */
static inline uint8_t test_pattern(size_t i)
{
    return (uint8_t)(i * 7 + (i >> 8));
}

/* GET /done?ok=1 (or ok=0) sets this: 0 not called yet, 1 passed, -1 failed. */
int test_routes_done(void);
void test_routes_reset(void);

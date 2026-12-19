/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/*
 * net_time - the calendar clock.
 *
 * The board has no battery-backed clock: after every reset it believes it
 * is 1970. TLS needs the real date to check certificates, so set the clock
 * once per boot, after Wi-Fi is up:
 *
 *     net_time_sync(10000);
 *
 * Times are UTC, in seconds since 1970-01-01 ("Unix time").
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NET_TIME_DEFAULT_SERVER  "pool.ntp.org"

/* Fetch the time from the internet (SNTP, over UDP) and set the clock.
 * Returns false if no answer arrived within timeout_ms. Afterwards the
 * clock is corrected again in the background about once an hour. */
bool net_time_sync(uint32_t timeout_ms);

/* The same, from a server of your choice (name or address). */
bool net_time_sync_from(const char *server, uint32_t timeout_ms);

/* True once the clock holds a plausible date (2024 or later). */
bool net_time_is_set(void);

/* Set the clock by hand, e.g. from a value received another way. */
void net_time_set(int64_t unix_seconds);

int64_t net_time_now(void);

/* The current time as "2026-12-17 20:31:05 UTC" (needs cap >= 24). */
void net_time_text(char *buf, size_t cap);

#ifdef __cplusplus
}
#endif

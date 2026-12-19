/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/*
 * net_provision - enter Wi-Fi credentials and other settings on the serial console.
 *
 * Works with a person typing in a monitor, or with tools/board_setup.py
 * (./run.sh <app> wifi-set, ./run.sh <app> set KEY VALUE,
 * ./run.sh <app> put-file LOCAL NAME), which answers the same prompts.
 * The Wi-Fi password is shown as stars.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Call once at boot, after storage_mount() and before net_wifi_start().
 *
 *  - No Wi-Fi credentials stored: asks for them and waits until entered.
 *  - Then, for window_ms, offers a setup prompt ("press Enter"). Commands:
 *        wifi             enter the Wi-Fi name and password again
 *        set KEY VALUE    store a setting (storage_kv_set)
 *        mac MODE         private | random | factory | aa:bb:cc:dd:ee:ff
 *        put NAME SIZE CRC   store a file (storage_write), e.g. a certificate;
 *                         see below
 *        (empty line)     continue booting
 *    Pass 0 to skip the offer.
 *
 * Returns true if valid Wi-Fi credentials are stored when it returns.
 */
bool net_provision_serial(uint32_t window_ms);

/* ---- File transfer ----------------------------------------------------- */

/*
 * "put NAME SIZE CRC" stores a file sent from the computer: NAME is its name
 * in storage, SIZE its length in bytes (decimal) and CRC the CRC-32 of its
 * content (hex, as zlib and PNG compute it). The board then asks for the
 * content with one "data> " prompt per line: hex digits, two for each byte,
 * at most 64 bytes in a line. The lines are not echoed. After the last byte
 * the content is checked against the CRC and written in one step, and the
 * board prints "saved NAME (SIZE bytes)" or "not saved: <why>". An empty
 * line cancels.
 *
 * The two calls below are that transfer without the console. One transfer
 * at a time.
 */
#define NET_PROVISION_PUT_MAX  16384    /* largest file, in bytes; it is held in memory until complete */

/* Start a transfer. Returns NULL, or the reason it cannot start. */
const char *net_provision_put_begin(const char *name, size_t size, uint32_t crc);

/* Add one line of hex. *left (may be NULL) gets the number of bytes still
 * missing; at 0 the file has been checked and stored. Returns NULL, or the
 * reason the transfer failed: it is then over and nothing was stored. */
const char *net_provision_put_line(const char *hex, size_t *left);

#ifdef __cplusplus
}
#endif

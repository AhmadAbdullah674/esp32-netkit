/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/* What net_tls has to do itself with CONFIG_MBEDTLS_DYNAMIC_BUFFER=y. The
 * build leaves this file out without that option. */

#include "net_tls_dynamic.h"

#include <stdint.h>
#include <string.h>

#include "esp_mbedtls_dynamic_impl.h"       /* private to ESP-IDF's mbedtls component */

/* With the option, ESP-IDF makes the receive buffer as large as the record
 * that is coming. But mbedTLS may read further records into the same
 * buffer: the rest of a handshake message that is split over several, or
 * the record after one that it skips (an alert, an empty one). It compares
 * their size with the full 16 KB only, so a larger record would be written
 * past the end of the heap block. Whoever can change what arrives can do
 * that, before any certificate is checked.
 *
 * Espressif has corrected this (commits c21756db, cd23f4cb and 833142f6).
 * v6.2-beta1 has the correction; v6.0.3 and v6.1.1 do not. */
bool net_tls_dynamic_fits(const mbedtls_ssl_context *ssl, const unsigned char *buf, size_t len)
{
    const unsigned char *start = ssl->MBEDTLS_PRIVATE(in_buf);
    if (start == NULL) {
        return true;
    }
    const struct esp_mbedtls_ssl_buf *block =
        (const struct esp_mbedtls_ssl_buf *)(start - SSL_BUF_HEAD_OFFSET_SIZE);
    uintptr_t from = (uintptr_t)start, to = from + block->len, at = (uintptr_t)buf;
    /* A record's header goes to an array of ESP-IDF first, which is not in
     * the buffer. "at == to" is in it: the next part of a split message
     * starts where the last one ended, which may be the very end. */
    return at < from || at > to || len <= to - at;
}

/* The option had a second fault, in the send buffer that ESP-IDF keeps
 * between records: 37 bytes, into which mbedTLS writes alerts of up to 93.
 * That one is corrected in ESP-IDF itself, by
 * tools/patches/esp-idf-mbedtls-dynamic-send-buffer.patch, which setup.sh
 * applies. A build with the option stops if the patch is missing
 * (tools/kit_tls_check.cmake). */

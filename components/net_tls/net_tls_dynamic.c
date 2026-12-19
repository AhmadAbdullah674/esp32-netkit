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

/* Why no cipher suites with CBC: after each send, ESP-IDF replaces the send
 * buffer by one of 37 bytes (TX_IDLE_BUFFER_SIZE in its
 * port/dynamic/esp_mbedtls_dynamic_impl.c). That is room for the header of
 * a record, but mbedTLS also writes its alerts into it, the error messages
 * to the other side. An encrypted alert takes
 *     13 + 16 + 64 = 93 bytes with CBC and SHA-384, 77 with SHA-256,
 *     13 + 8 + 2 + 16 = 39 bytes with GCM.
 * With CBC, that is up to 56 bytes past the end of the heap block. The two
 * bytes of GCM fall into what the heap adds to round the block up to whole
 * words; only its checker notices them (CONFIG_HEAP_POISONING_LIGHT=y, as in
 * tools/sdkconfig.debug), and then stops the program.
 *
 * The correction would be a TX_IDLE_BUFFER_SIZE of at least 93. v6.0 to
 * v6.0.3, v6.1.1 and v6.2-beta1 do not have it, and the kit does not patch
 * ESP-IDF. Look at that line again whenever IDF_VERSION in setup.sh changes:
 * once it is large enough, the functions below are not needed any more. */
static int s_suites[48];        /* ends with 0 */

/* At start-up, so that no two tasks can do it at the same time. */
__attribute__((constructor)) static void choose_suites(void)
{
    size_t n = 0;
    for (const int *id = mbedtls_ssl_list_ciphersuites(); *id != 0; id++) {
        if (n + 1 < sizeof(s_suites) / sizeof(s_suites[0]) &&
            strstr(mbedtls_ssl_get_ciphersuite_name(*id), "-CBC-") == NULL) {
            s_suites[n++] = *id;
        }
    }
}

const int *net_tls_dynamic_suites(void)
{
    return s_suites;
}

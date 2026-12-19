/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/* Private to net_tls: what CONFIG_MBEDTLS_DYNAMIC_BUFFER=y asks for. */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "mbedtls/ssl.h"

/* May len bytes be written to buf? False if buf is in the receive buffer of
 * the connection and they do not fit. */
bool net_tls_dynamic_fits(const mbedtls_ssl_context *ssl, const unsigned char *buf, size_t len);

/* The cipher suites to offer: all but those with CBC, which need more room
 * than the send buffer has that ESP-IDF keeps between records. */
const int *net_tls_dynamic_suites(void);

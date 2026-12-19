/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/* Shared between the parts of net_http: the common code (net_http_common.c)
 * and whichever client implementation is built (net_http.c or net_http_esp.c). */
#pragma once

#include "net_http.h"

/* Make a client. one_shot: the server is asked to close after the reply. */
http_client_t *http_client_new(const char *url, uint32_t timeout_ms, bool one_shot);

/* Give up on the reply being read (its body does not fit, for example). */
void http_client_abandon(http_client_t *c);

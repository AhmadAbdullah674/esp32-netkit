/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/* Shared between the parts of net_ws: the kit's framing (net_ws.c) and, when
 * CONFIG_NET_WS_IMPL_ESPRESSIF is set, the client on Espressif's transport
 * (net_ws_esp.c).
 *
 * With the Espressif client there are two kinds of ws_t: one made by
 * ws_attach() (the kit's framing, used by the HTTP server on this device)
 * and one made by ws_connect() (Espressif's transport). Each begins with a
 * byte that tells its kind. The kit's functions are then compiled under
 * kit_ names, and net_ws_esp.c provides the public names and passes each
 * call on to the right kind.
 *
 * Without the Espressif client this header changes nothing. */
#pragma once

#include "net_ws.h"
#include "sdkconfig.h"

#if CONFIG_NET_WS_IMPL_ESPRESSIF

#define WS_KIND_KIT        0    /* what calloc() leaves, so ws_attach() need not set it */
#define WS_KIND_TRANSPORT  1

bool kit_ws_send(ws_t *ws, ws_type_t type, const void *data, size_t len);
bool kit_ws_send_text(ws_t *ws, const char *text);
bool kit_ws_send_binary(ws_t *ws, const void *data, size_t len);
bool kit_ws_send_begin(ws_t *ws, ws_type_t type, size_t total_len);
bool kit_ws_send_part(ws_t *ws, const void *data, size_t len);
bool kit_ws_send_fragment(ws_t *ws, ws_type_t type, const void *data, size_t len, bool last);
int kit_ws_recv(ws_t *ws, void *buf, size_t cap, ws_msg_t *msg, uint32_t timeout_ms);
bool kit_ws_ping(ws_t *ws);
unsigned kit_ws_pong_count(const ws_t *ws);
int kit_ws_close_code(const ws_t *ws);
void kit_ws_close(ws_t *ws);

/* net_ws.c defines this before it includes this header. */
#ifdef NET_WS_KIT_SOURCE
#define ws_send           kit_ws_send
#define ws_send_text      kit_ws_send_text
#define ws_send_binary    kit_ws_send_binary
#define ws_send_begin     kit_ws_send_begin
#define ws_send_part      kit_ws_send_part
#define ws_send_fragment  kit_ws_send_fragment
#define ws_recv           kit_ws_recv
#define ws_ping           kit_ws_ping
#define ws_pong_count     kit_ws_pong_count
#define ws_close_code     kit_ws_close_code
#define ws_close          kit_ws_close
#endif

#endif /* CONFIG_NET_WS_IMPL_ESPRESSIF */

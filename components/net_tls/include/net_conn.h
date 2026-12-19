/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/*
 * net_conn - one connection that is either plain TCP or TLS.
 *
 * The protocols above (HTTP, WebSocket) use this, so the same code serves
 * http:// and https://, ws:// and wss://.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "net_socket.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct net_conn net_conn_t;

/* Connect; with use_tls also do the TLS handshake. NULL on failure
 * (see net_last_error()). */
net_conn_t *net_conn_open(const char *host, uint16_t port, bool use_tls, uint32_t timeout_ms);

/* A TLS connection on which the server agreed to speak the named protocol
 * (ALPN), for example "h2" (see net_tls_open_alpn). */
net_conn_t *net_conn_open_alpn(const char *host, uint16_t port, const char *protocol, uint32_t timeout_ms);

/* Server side: wrap a connection from net_tcp_accept(); with use_tls also
 * do the server's TLS handshake (see net_tls_accept). The socket then
 * belongs to the result; on failure it is closed and NULL is returned. */
net_conn_t *net_conn_accept(net_sock_t sock, bool use_tls, uint32_t timeout_ms);

/* Send all len bytes, or fail. */
bool net_conn_send(net_conn_t *conn, const void *data, size_t len, uint32_t timeout_ms);

/* Send as much as the network takes now, without waiting. Returns the number
 * of bytes taken, 0 if it takes none (then wait for NET_WRITABLE), or
 * NET_ERROR. After a 0, the next thing sent must be the same data again:
 * with TLS, a part of it may be on its way already. */
int net_conn_send_some(net_conn_t *conn, const void *data, size_t len);

/* Returns the byte count, NET_CLOSED, NET_TIMEOUT or NET_ERROR. */
int net_conn_recv(net_conn_t *conn, void *buf, size_t cap, uint32_t timeout_ms);

/* Wait until the network has brought something (NET_READABLE: data, or the
 * end of the connection), takes something (NET_WRITABLE), or either of them
 * (both). Returns which, 0 after timeout_ms, -1 on error. For tasks that
 * share a connection: unlike the calls above, this one may run while another
 * task uses it. Bytes that TLS has already taken in are not noticed, so call
 * net_conn_recv() until it returns NET_TIMEOUT before waiting for more. */
int net_conn_wait(net_conn_t *conn, int what, uint32_t timeout_ms);

/* NULL is ignored. */
void net_conn_close(net_conn_t *conn);

bool net_conn_is_tls(const net_conn_t *conn);

#ifdef __cplusplus
}
#endif

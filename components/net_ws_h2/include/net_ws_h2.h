/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/*
 * net_ws_h2 - several WebSockets on one TCP (and TLS) connection.
 *
 * ws_connect() (net_ws.h) makes one TCP connection for each WebSocket and
 * works with every WebSocket server. This component opens one HTTP/2
 * connection and carries each WebSocket in a stream of its own (RFC 8441),
 * so a further WebSocket to the same server is open after one round trip,
 * without a connection and a TLS handshake of its own:
 *
 *     ws_h2_t *h2 = ws_h2_open("wss://example.com", 10000);
 *     ws_t *chat   = ws_h2_connect(h2, "/chat", NULL);
 *     ws_t *alerts = ws_h2_connect(h2, "/alerts", NULL);
 *
 *     ws_send_text(chat, "hello");            the calls of net_ws.h, unchanged
 *     ws_recv(alerts, buf, sizeof(buf), &msg, 1000);
 *
 *     ws_close(chat);
 *     ws_close(alerts);
 *     ws_h2_close(h2);
 *
 * The server must support this. Many do not. ws_h2_open() then fails, and
 * net_last_error() (net_socket.h) says why, for example:
 *     "the server does not speak HTTP/2 on this port"
 *     "the server does not offer WebSockets over HTTP/2"
 * Use ws_connect() for such a server. (Without TLS, a server that does not
 * know HTTP/2 may also just hang up, and the reason is then that.)
 *
 * Tasks: each ws_t may be used by one task at a time, as always, and
 * different ws_t of one connection may be used by different tasks. They do
 * not hold each other up: what has arrived on one can be read while another
 * one sends, and long messages take turns on the wire. One task can also
 * serve several WebSockets, see ws_h2_wait(). A task of the component
 * receives for all of them in the background and answers the server's
 * HTTP/2 pings.
 *
 * Memory: about 50 KB for the connection with TLS and 6 KB for each
 * WebSocket on it. This is not the way to save memory: connections of their
 * own with CONFIG_MBEDTLS_DYNAMIC_BUFFER=y (tools/sdkconfig.many_tls) take
 * less. docs/websocket-sharing.md has the figures, explains when sharing a
 * connection is worth it, and says what a server needs.
 *
 * When the connection ends, all its WebSockets report it (WS_CLOSED or
 * WS_ERROR). Close them, close the connection, and open it again. A
 * connection that takes no data for timeout_ms, although there is some to
 * send, counts as ended.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "net_ws.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Receive buffer of each WebSocket. The server may send this many bytes
 * ahead of what ws_recv() has taken, and then has to wait. So a WebSocket
 * that is not read holds up only itself. */
#ifndef WS_H2_RX_BUFFER
#define WS_H2_RX_BUFFER  4096
#endif

/* How many extra header lines ws_h2_connect() takes. */
#define WS_H2_MAX_HEADERS  8

typedef struct ws_h2 ws_h2_t;

/* Connect to the server named in url (the path is ignored here) and check
 * that it carries WebSockets over HTTP/2. wss:// (or https://) uses TLS
 * and needs what net_tls.h needs: a root certificate and the clock.
 * ws:// (or http://) expects HTTP/2 without TLS from the first byte, which
 * only servers set up for it understand. timeout_ms applies to every
 * network step of this connection and its WebSockets. NULL on failure. */
ws_h2_t *ws_h2_open(const char *url, uint32_t timeout_ms);

/* Open a WebSocket on the connection. path begins with "/". headers: extra
 * request header lines, each ending in "\r\n" (for example
 * "Sec-WebSocket-Protocol: chat\r\n"), or NULL. Returns NULL on failure.
 * Use the result with the calls of net_ws.h and end it with ws_close().
 *
 * A server that is about to stop may refuse new WebSockets on a connection
 * ("the server takes no new WebSockets on this connection") while those
 * already open go on. The connection ends when the last of them has. */
ws_t *ws_h2_connect(ws_h2_t *h2, const char *path, const char *headers);

/* For a task that serves several WebSockets of the connection: wait up to
 * timeout_ms until at least one of them has something for ws_recv(), data
 * or its end. Then call ws_recv() on each with a timeout of 0. Returns
 * false if nothing arrived.
 *
 *     ws_t *ws[3] = { chat, alerts, log };
 *     if (ws_h2_wait(h2, ws, 3, 1000)) { ... ws_recv(ws[i], ..., 0) ... }
 *
 * NULL in the list is skipped. A WebSocket that has ended counts until
 * ws_close() is called on it: close it, and put NULL in its place. When the
 * connection itself has ended, this returns true at once, every time.
 *
 * To wait for a WebSocket is to use it: leave out the ones that other tasks
 * use. Those tasks can call ws_recv() on them meanwhile, or wait for a list
 * of their own. */
bool ws_h2_wait(ws_h2_t *h2, ws_t *const ws[], size_t count, uint32_t timeout_ms);

/* False once the connection has ended or failed: close it and open a new
 * one. */
bool ws_h2_is_open(ws_h2_t *h2);

/* Say goodbye, close the connection and free it. Fails, and does nothing,
 * while any of its WebSockets is still open: ws_close() them first. No
 * other task may use the connection any more. NULL is ignored. */
bool ws_h2_close(ws_h2_t *h2);

#ifdef __cplusplus
}
#endif

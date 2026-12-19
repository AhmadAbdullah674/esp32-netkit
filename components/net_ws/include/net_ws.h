/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/*
 * net_ws - WebSocket (RFC 6455), for ws:// and wss://.
 *
 * A WebSocket starts as an HTTP request and then stays open; both sides
 * may send messages at any time. A message is text (UTF-8) or binary.
 *
 *     ws_t *ws = ws_connect("wss://example.com/feed", NULL, 10000);
 *     ws_send_text(ws, "hello");
 *     ws_send_binary(ws, bytes, sizeof(bytes));
 *
 *     ws_msg_t msg;
 *     int n = ws_recv(ws, buf, sizeof(buf), &msg, 5000);
 *     if (n >= 0 && msg.final) { ... n bytes of msg.type ... }
 *
 *     ws_close(ws);
 *
 * Pings from the other side are answered inside ws_recv(), so call it
 * regularly. A timeout of 0 only looks at what has already arrived.
 *
 * The same ws_t functions serve connections accepted by the HTTP server on
 * this device (net_http_server.h), and several WebSockets that share one
 * TCP connection to a server that supports it (net_ws_h2.h).
 *
 * A ws_t may be used by one task at a time. A connection uses about
 * 1.2 KB of heap (plus TLS for wss://).
 *
 * Kept out on purpose, to stay small: compression (permessage-deflate)
 * and checking that received text is valid UTF-8.
 *
 * ws_connect() is this repo's own client unless menuconfig ("Kit:
 * WebSocket client") selects Espressif's WebSocket transport; the calls
 * are the same, and the help text there lists what differs.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ws ws_t;

typedef enum {
    WS_TEXT = 1,
    WS_BINARY = 2,
} ws_type_t;

/* Results of ws_recv(), besides a byte count. */
#define WS_ERROR    (-1)    /* see net_last_error(); the connection is unusable */
#define WS_TIMEOUT  (-2)    /* nothing arrived in time; the connection is still usable */
#define WS_CLOSED   (-3)    /* the other side closed; see ws_close_code() */

/* Outgoing data is collected in a buffer of this size before it is sent. */
#ifndef WS_TX_BUFFER
#define WS_TX_BUFFER  1024
#endif

typedef struct {
    ws_type_t type;         /* of the message this data belongs to */
    bool final;             /* true: this data completes the message */
} ws_msg_t;

/* Connect and do the opening handshake. url starts with ws:// or wss://.
 * headers: extra request header lines, each ending in "\r\n" (for example
 * "Sec-WebSocket-Protocol: chat\r\n"), or NULL. timeout_ms applies to the
 * handshake and to every later send. wss:// needs what net_tls.h needs: a
 * root certificate and the clock. Returns NULL on failure, and
 * net_last_error() (net_socket.h) says why. */
ws_t *ws_connect(const char *url, const char *headers, uint32_t timeout_ms);

/* Send one whole message. */
bool ws_send(ws_t *ws, ws_type_t type, const void *data, size_t len);
bool ws_send_text(ws_t *ws, const char *text);
bool ws_send_binary(ws_t *ws, const void *data, size_t len);

/*
 * Send one message whose length is known but whose data is not in one
 * buffer (for example an image produced line by line):
 *
 *     ws_send_begin(ws, WS_BINARY, total);
 *     ws_send_part(ws, part, part_len);       as often as needed, total bytes in all
 *
 * ws_recv() may be called in between, to take in what the other side sends
 * meanwhile; a ping that arrives before all the bytes have been given is
 * not answered.
 */
bool ws_send_begin(ws_t *ws, ws_type_t type, size_t total_len);
bool ws_send_part(ws_t *ws, const void *data, size_t len);

/* Send one message in pieces when its length is not known in advance.
 * Each call sends one piece; last = true on the final one. */
bool ws_send_fragment(ws_t *ws, ws_type_t type, const void *data, size_t len, bool last);

/*
 * Receive message data: waits up to timeout_ms, then stores up to cap
 * bytes in buf. Returns the byte count (0 for an empty message) and fills
 * in msg, or WS_TIMEOUT, WS_CLOSED, WS_ERROR.
 *
 * A message that fits in buf arrives in one call with msg->final true.
 * A longer one continues in the next calls until msg->final is true.
 * If the time runs out in the middle of a message, what has arrived is
 * returned with msg->final false. Text is not ended with a 0.
 */
int ws_recv(ws_t *ws, void *buf, size_t cap, ws_msg_t *msg, uint32_t timeout_ms);

/* Ask the other side for a sign of life; ws_recv() takes in its answer.
 * ws_pong_count() tells how many answers have arrived so far. */
bool ws_ping(ws_t *ws);
unsigned ws_pong_count(const ws_t *ws);

/* After WS_CLOSED: the status code the other side gave (1000 = normal,
 * 1005 = none given, 1006 = the connection just ended). 0 while open. */
int ws_close_code(const ws_t *ws);

/* Say goodbye, wait briefly for the other side's goodbye, and free the
 * connection. NULL is ignored. Not for connections handed out by the HTTP
 * server: it closes those itself. */
void ws_close(ws_t *ws);

/* ---- For servers and other transports ---------------------------------- */

/* How a ws_t reaches the network. recv returns the byte count, NET_CLOSED,
 * NET_TIMEOUT or NET_ERROR (net_socket.h). close may be NULL. */
typedef struct {
    int  (*recv)(void *ctx, void *buf, size_t cap, uint32_t timeout_ms);
    bool (*send)(void *ctx, const void *data, size_t len, uint32_t timeout_ms);
    void (*close)(void *ctx);
    void *ctx;
} ws_io_t;

/* Make a ws_t on a connection whose handshake is already done.
 * is_client decides the masking the protocol asks for. */
ws_t *ws_attach(const ws_io_t *io, bool is_client, uint32_t timeout_ms);

/* The Sec-WebSocket-Accept value a server answers to a client's
 * Sec-WebSocket-Key. */
#define WS_ACCEPT_LEN  29
bool ws_accept_key(const char *key, char accept[WS_ACCEPT_LEN]);

#ifdef __cplusplus
}
#endif

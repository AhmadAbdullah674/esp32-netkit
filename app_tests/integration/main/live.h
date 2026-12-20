/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/* Shared by the live tests: where the computer's test servers are. */
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "net_ws.h"

/* Ports of the test servers on the computer (tools/echo_server.py,
 * test_server.py, h2_server.py, grpc_server.py), counted from the setting
 * test.port (7777). */
enum {
    LIVE_ECHO = 0,          /* TCP and UDP echo */
    LIVE_HTTP = 4,          /* http:// and ws:// */
    LIVE_HTTPS = 5,         /* https:// and wss://, good certificate */
    LIVE_WRONG_ISSUER = 6,  /* certificate signed by a root the board does not trust */
    LIVE_WRONG_HOST = 7,    /* certificate for another host */
    LIVE_EXPIRED = 8,       /* certificate expired */
    LIVE_H2 = 9,            /* HTTP/2 over TLS */
    LIVE_H2_PLAIN = 10,     /* HTTP/2 without TLS */
    LIVE_GRPC = 11,         /* gRPC over TLS */
    LIVE_GRPC_PLAIN = 12,   /* gRPC without TLS */
    LIVE_SPLIT = 13,        /* LIVE_HTTPS, with the server's bytes cut into small packets */
    LIVE_TWO_RECORDS = 14,  /* LIVE_HTTPS, with the server's certificate in two TLS records */
    LIVE_NO_PROTOCOL = 15,  /* refuses the TLS handshake because of the protocol asked for (ALPN) */
    LIVE_WARNING = 16,      /* LIVE_HTTPS, with a warning in front of the server's certificate */
    LIVE_CBC_ONLY = 17,     /* https://, good certificate, only cipher suites with CBC */
    LIVE_DAMAGED = 18,      /* LIVE_HTTPS, with one bit wrong in the first record of data from the server */
    LIVE_CBC_DAMAGED = 19,  /* LIVE_CBC_ONLY, with the same damage */
};

/* Write "scheme://<computer>:<port><path>" into url. Fails the test if the
 * computer's address is not stored on the board. */
void live_url(char *url, size_t cap, const char *scheme, int port_offset, const char *path);

/* Set the clock (once) and store the test certificates on the board, as
 * TLS needs them. Fails the test if the time cannot be fetched. */
void live_need_tls(void);

/* Checks on an open WebSocket to the echo at /ws, however it was opened
 * (defined in test_net_ws_live.c). They fail the test if something is wrong. */
void live_ws_ask(ws_t *ws, const char *text, const char *want);     /* send text, expect the reply want */
void live_ws_echo_binary(ws_t *ws, size_t size);                    /* size pattern bytes there and back */
void live_ws_server_messages(ws_t *ws);     /* pings, fragments, empty and long messages from the server */

/* Byte i of the test pattern (the same as pattern() in tools/ws_session.py). */
static inline uint8_t live_pattern(size_t i)
{
    return (uint8_t)(i * 7 + (i >> 8));
}

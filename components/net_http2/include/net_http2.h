/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/*
 * net_http2 - small HTTP/2 client, on the nghttp2 library.
 *
 * The calls mirror net_http.h (HTTP/1.1) and use its request and reply
 * structures, so code moves from one to the other by changing the prefix.
 *
 * 1. One call, whole body into a buffer:
 *
 *        char body[512];
 *        http_response_t resp;
 *        int n = http2_get("https://example.com/status", body, sizeof(body), &resp);
 *        if (n >= 0 && resp.status == 200) { ... }
 *
 * 2. A client object, for several requests on one connection, large
 *    downloads read in pieces, and access to the reply's headers and
 *    trailers:
 *
 *        http2_client_t *c = http2_client_open("https://example.com", 10000);
 *        http_request_t req = { .url = "/big.bin" };
 *        http_response_t resp;
 *        if (http2_client_request(c, &req, &resp)) {
 *            int n;
 *            while ((n = http2_client_read(c, buf, sizeof(buf))) > 0) { ... }
 *        }
 *        http2_client_close(c);
 *
 * Which URL means what:
 *   https://  TLS, and the server must agree to HTTP/2 in the TLS handshake
 *             (ALPN protocol "h2"). Needs what net_tls.h needs: a root
 *             certificate and the clock.
 *   http://   HTTP/2 without TLS, from the first byte ("prior knowledge").
 *             For servers known to speak it: test servers, gRPC inside a
 *             private network. Web servers answer http:// with HTTP/1.1
 *             only; there is no upgrade from it here.
 *
 * A status such as 404 or 500 is a successful call: the server answered.
 * A call fails only when no proper answer arrived; net_last_error()
 * (net_socket.h) then says why, e.g. "the server does not speak HTTP/2 on
 * this port", "timed out", "the HTTP/2 stream was reset (REFUSED_STREAM)".
 *
 * Kept out on purpose, to stay small:
 *   - several requests at the same time on one connection: a request is
 *     finished, or given up, before the next one starts;
 *   - server push (refused), request bodies sent in pieces, redirects,
 *     compression, cookies.
 *
 * Nothing runs in the background: the connection is looked after only
 * inside these calls. A server that checks on idle connections may close
 * one that was left alone for long; the next request then connects again.
 *
 * Memory per open client: about 23 KB of heap (4 KB here, 19 KB in nghttp2,
 * of which 16 KB is its send buffer, of a fixed size), plus what header
 * compression remembers of earlier headers (up to about 5 KB), next to
 * what the TLS connection uses. From structure sizes in the ESP32 build,
 * not yet measured on a board; the live tests print the real figure.
 * A client may be used by one task at a time.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "net_http.h"

#ifdef __cplusplus
extern "C" {
#endif

#define HTTP2_ERROR  (-1)

/* How many header lines a request may carry in http_request_t.headers, or
 * headers in http2_client_exchange(). */
#define HTTP2_MAX_REQUEST_HEADERS  16

/* How many bytes of a reply's headers, and of its trailers, each client
 * keeps for http2_client_header() and http2_client_trailer(). */
#ifndef HTTP2_HEADER_SIZE
#define HTTP2_HEADER_SIZE   1024
#endif
#ifndef HTTP2_TRAILER_SIZE
#define HTTP2_TRAILER_SIZE  384
#endif

typedef struct http2_client http2_client_t;

/* ---- One call ---------------------------------------------------------- */

/* GET url. The body is stored in buf with a final 0 added, so text can be
 * printed directly. Returns the body length, or HTTP2_ERROR - also when
 * the body does not fit in cap - 1 bytes. resp may be NULL. */
int http2_get(const char *url, void *buf, size_t cap, http_response_t *resp);

/* POST body to url; the reply body is stored as for http2_get(). */
int http2_post(const char *url, const char *content_type, const void *body, size_t body_len,
               void *buf, size_t cap, http_response_t *resp);

/* ---- Client object ----------------------------------------------------- */

/* Connect to the server named in url (the path is ignored here) and start
 * HTTP/2 with it. timeout_ms applies to every network step of this client. */
http2_client_t *http2_client_open(const char *url, uint32_t timeout_ms);

/*
 * Send a request and read the status and headers of the reply.
 *
 * req is used as in net_http.h, with these differences:
 *   - the whole body must be in req->body (no sending in pieces);
 *   - header lines that HTTP/2 does not allow are left out: Connection,
 *     Keep-Alive, Proxy-Connection, Transfer-Encoding, Upgrade and Host
 *     (the host comes from the URL).
 * If the connection was closed meanwhile, it is opened again first. What
 * was not read of the previous reply is given up.
 */
bool http2_client_request(http2_client_t *c, const http_request_t *req, http_response_t *resp);

/* Read the next part of the reply body.
 * Returns the byte count, 0 at the end of the body, or HTTP2_ERROR. */
int http2_client_read(http2_client_t *c, void *buf, size_t cap);

/* Read the whole body into buf and add a final 0. Returns the length, or
 * HTTP2_ERROR - also when it does not fit in cap - 1 bytes. */
int http2_client_read_all(http2_client_t *c, void *buf, size_t cap);

/* Look up a header of the last reply, e.g. "content-type". Names are not
 * case-sensitive. False if absent or longer than cap - 1. The client keeps
 * up to HTTP2_HEADER_SIZE bytes of headers; what does not fit is dropped. */
bool http2_client_header(http2_client_t *c, const char *name, char *value, size_t cap);

/* The same for a trailer: a header the server sends after the body. They
 * are complete once http2_client_read() has returned 0. gRPC reports the
 * result of a call this way. */
bool http2_client_trailer(http2_client_t *c, const char *name, char *value, size_t cap);

/* NULL is ignored. */
void http2_client_close(http2_client_t *c);

/* ---- For protocols on top of HTTP/2 (net_grpc uses this) ---------------- */

typedef struct {
    const char *name;
    const char *value;
} http2_header_t;

/* Like http2_client_request(), but the request carries exactly the given
 * headers, after the four HTTP/2 itself needs (method, scheme, host, path):
 * no content-type, content-length or user-agent is added. path starts
 * with "/". body may be NULL when body_len is 0. */
bool http2_client_exchange(http2_client_t *c, const char *method, const char *path,
                           const http2_header_t *headers, size_t header_count,
                           const void *body, size_t body_len, http_response_t *resp);

#ifdef __cplusplus
}
#endif

/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/*
 * net_http - small HTTP/1.1 client, for http:// and https://.
 *
 * Two ways to use it:
 *
 * 1. One call, whole body into a buffer:
 *
 *        char body[512];
 *        http_response_t resp;
 *        int n = http_get("https://example.com/status", body, sizeof(body), &resp);
 *        if (n >= 0 && resp.status == 200) { ... }
 *
 * 2. A client object, for several requests on one connection (keep-alive),
 *    large downloads or uploads read and written in pieces, and access to
 *    the response headers:
 *
 *        http_client_t *c = http_client_open("https://example.com", 10000);
 *        http_request_t req = { .url = "/big.bin" };
 *        http_response_t resp;
 *        if (http_client_request(c, &req, &resp)) {
 *            int n;
 *            while ((n = http_client_read(c, buf, sizeof(buf))) > 0) { ... }
 *        }
 *        http_client_close(c);
 *
 * A status such as 404 or 500 is a successful call: the server answered.
 * A call fails only when no proper answer arrived; net_last_error()
 * (net_socket.h) then says why.
 *
 * Kept out on purpose, to stay small: following redirects (read the
 * "Location" header and request again), compression, cookies,
 * authentication schemes. Add an "Authorization: ..." line yourself.
 *
 * https:// needs what net_tls.h needs: a root certificate and the clock.
 * A client may be used by one task at a time. Each uses about 2.2 KB of heap.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define HTTP_ERROR               (-1)
#define HTTP_DEFAULT_TIMEOUT_MS  10000
#define HTTP_HOST_MAX            64     /* longest host name, including the final 0 */

/* Size of each client's buffer. It bounds the request line plus headers
 * sent, and the status line plus headers received. */
#ifndef HTTP_BUFFER_SIZE
#define HTTP_BUFFER_SIZE         2048
#endif

typedef struct {
    const char *method;         /* NULL: "POST" if there is a body, else "GET" */
    const char *url;            /* full URL; with an open client, a path like "/data?x=1" is enough.
                                 * A full URL for another server makes the client connect there. */
    const char *headers;        /* extra header lines, each ending in "\r\n"; NULL for none.
                                 * A User-Agent line here replaces the client's own. */
    const char *content_type;   /* of the body; NULL: "application/octet-stream" */
    const void *body;           /* request body; NULL with body_len > 0: send it with http_client_write() */
    size_t body_len;
} http_request_t;

typedef struct {
    int status;                 /* 200, 404, ... */
    long content_length;        /* from the server; -1 if it did not say */
} http_response_t;

typedef struct http_client http_client_t;

/* ---- One call ---------------------------------------------------------- */

/* GET url. The body is stored in buf with a final 0 added, so text can be
 * printed directly. Returns the body length, or HTTP_ERROR - also when the
 * body does not fit in cap - 1 bytes. resp may be NULL. */
int http_get(const char *url, void *buf, size_t cap, http_response_t *resp);

/* POST body to url; the reply body is stored as for http_get(). */
int http_post(const char *url, const char *content_type, const void *body, size_t body_len,
              void *buf, size_t cap, http_response_t *resp);

/* ---- Client object ----------------------------------------------------- */

/* Connect to the server named in url (the path is ignored here).
 * timeout_ms applies to every network step of this client. */
http_client_t *http_client_open(const char *url, uint32_t timeout_ms);

/* Send a request and read the status and headers of the reply. If the
 * server closed the idle connection meanwhile, it is opened again first. */
bool http_client_request(http_client_t *c, const http_request_t *req, http_response_t *resp);

/* Read the next part of the reply body.
 * Returns the byte count, 0 at the end of the body, or HTTP_ERROR. */
int http_client_read(http_client_t *c, void *buf, size_t cap);

/* Read the whole body into buf and add a final 0. Returns the length, or
 * HTTP_ERROR - also when it does not fit in cap - 1 bytes. */
int http_client_read_all(http_client_t *c, void *buf, size_t cap);

/* Look up a header of the last reply, e.g. "Content-Type". Names are not
 * case-sensitive. False if absent or longer than cap - 1. */
bool http_client_header(http_client_t *c, const char *name, char *value, size_t cap);

/* The status line and all headers of the last reply as the server sent
 * them, the empty line at their end included: *len bytes, with no final 0.
 * They stay valid until the next request on this client. NULL (and *len
 * 0) if there is no reply. */
const char *http_client_head(http_client_t *c, size_t *len);

/* NULL is ignored. */
void http_client_close(http_client_t *c);

/* ---- Request body sent in pieces --------------------------------------- */

/*
 * For a body that is not in one buffer. Set req.body = NULL and
 * req.body_len to the total, then:
 *
 *     http_client_begin(c, &req);              sends the request line and headers
 *     http_client_write(c, part, part_len);    as often as needed, body_len bytes in total
 *     http_client_finish(c, &resp);            reads the status and headers
 */
bool http_client_begin(http_client_t *c, const http_request_t *req);
bool http_client_write(http_client_t *c, const void *data, size_t len);
bool http_client_finish(http_client_t *c, http_response_t *resp);

/* ---- Message heads (shared with the HTTP server and net_ws) -------------- */

/* The blank line that ends a request or reply head: a pointer to its
 * CR LF CR LF in buf, or NULL if it has not arrived yet. */
char *http_find_head_end(char *buf, size_t len);

/* Look up a header in a complete head (first line, header lines, blank
 * line). Names are not case-sensitive. False if absent or longer than
 * cap - 1. */
bool http_find_header(const char *head, size_t head_len, const char *name, char *value, size_t cap);

/* ---- URLs -------------------------------------------------------------- */

typedef struct {
    bool tls;                   /* https:// or wss:// */
    uint16_t port;              /* given in the URL, or 80 / 443 */
    bool default_port;          /* the URL did not give a port */
    char host[HTTP_HOST_MAX];
    const char *path;           /* points into the URL: path and query; "/" if the URL has none */
    size_t path_len;            /* without any "#fragment" */
} http_url_t;

/* Accepts http://, https://, ws:// and wss://. */
bool http_parse_url(const char *url, http_url_t *out);

#ifdef __cplusplus
}
#endif

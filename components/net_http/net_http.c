/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/* net_http, this repo's own client: HTTP/1.1 over net_conn (plain TCP or TLS).
 * Built unless CONFIG_NET_HTTP_IMPL_ESPRESSIF is set. */

#include "net_http_priv.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "net_conn.h"
#include "net_socket.h"

typedef enum {
    BODY_NONE,          /* no body, or the body has been read to its end */
    BODY_LENGTH,        /* Content-Length: remaining counts the bytes left */
    BODY_CHUNKED,       /* Transfer-Encoding: chunked: remaining counts the current chunk */
    BODY_UNTIL_CLOSE,   /* neither: the body ends when the server closes */
} body_mode_t;

struct http_client {
    net_conn_t *conn;
    char host[HTTP_HOST_MAX];
    uint16_t port;
    bool tls;
    bool default_port;
    bool one_shot;              /* ask the server to close after the reply */
    uint32_t timeout_ms;

    bool used;                  /* a request was already sent on this connection */
    bool awaiting_reply;        /* request sent, reply headers not read yet */
    bool head_request;
    bool keep_alive;            /* the connection may serve another request after this reply */
    size_t body_to_send;        /* request body bytes still owed through http_client_write() */

    body_mode_t mode;
    bool chunk_started;
    uint64_t remaining;

    /* buf holds the outgoing request head, then the reply: status line and
     * headers in [0, head_len), and in [pos, len) any body bytes that
     * arrived in the same read. The headers stay until the next request. */
    size_t head_len;
    size_t len;
    size_t pos;
    char buf[HTTP_BUFFER_SIZE];
};

/* ---- Small helpers ----------------------------------------------------- */

static void drop_connection(http_client_t *c)
{
    net_conn_close(c->conn);
    c->conn = NULL;
    c->used = false;
    c->awaiting_reply = false;
    c->body_to_send = 0;
}

/* The reply body has been read to its end. */
static void body_finished(http_client_t *c)
{
    c->mode = BODY_NONE;
    if (!c->keep_alive) {
        drop_connection(c);
    }
}

/* True if the header lines in text include one called name. */
static bool has_header_line(const char *text, const char *name)
{
    size_t n = strlen(name);
    for (const char *line = text; line != NULL && *line != '\0';) {
        if (strncasecmp(line, name, n) == 0 && line[n] == ':') {
            return true;
        }
        line = strstr(line, "\r\n");
        line = (line != NULL) ? line + 2 : NULL;
    }
    return false;
}

/* Bytes of the reply after the headers: first what is already in buf, then the network. */
static int raw_read(http_client_t *c, void *dst, size_t cap, uint32_t timeout_ms)
{
    if (c->pos < c->len) {
        size_t n = c->len - c->pos;
        if (n > cap) {
            n = cap;
        }
        memcpy(dst, c->buf + c->pos, n);
        c->pos += n;
        return (int)n;
    }
    return net_conn_recv(c->conn, dst, cap, timeout_ms);
}

/* Read one line ending in LF into line, without the CR LF. Returns its length, or -1. */
static int read_line(http_client_t *c, char *line, size_t cap)
{
    size_t n = 0;
    for (;;) {
        char ch;
        int r = raw_read(c, &ch, 1, c->timeout_ms);
        if (r == NET_CLOSED) {
            net_set_error("connection closed before the whole body arrived");
        }
        if (r <= 0) {
            return -1;
        }
        if (ch == '\n') {
            line[n] = '\0';
            return (int)n;
        }
        if (ch != '\r' && n + 1 < cap) {
            line[n++] = ch;
        }
    }
}

/* ---- Client object ----------------------------------------------------- */

http_client_t *http_client_new(const char *url, uint32_t timeout_ms, bool one_shot)
{
    http_url_t u;
    if (!http_parse_url(url, &u)) {
        return NULL;
    }
    http_client_t *c = calloc(1, sizeof(*c));
    if (c == NULL) {
        net_set_error("out of memory");
        return NULL;
    }
    memcpy(c->host, u.host, sizeof(c->host));
    c->port = u.port;
    c->tls = u.tls;
    c->default_port = u.default_port;
    c->one_shot = one_shot;
    c->timeout_ms = (timeout_ms > 0) ? timeout_ms : HTTP_DEFAULT_TIMEOUT_MS;

    c->conn = net_conn_open(c->host, c->port, c->tls, c->timeout_ms);
    if (c->conn == NULL) {
        free(c);
        return NULL;
    }
    return c;
}

http_client_t *http_client_open(const char *url, uint32_t timeout_ms)
{
    return http_client_new(url, timeout_ms, false);
}

void http_client_abandon(http_client_t *c)
{
    c->mode = BODY_NONE;
    drop_connection(c);
}

void http_client_close(http_client_t *c)
{
    if (c != NULL) {
        net_conn_close(c->conn);
        free(c);
    }
}

bool http_client_begin(http_client_t *c, const http_request_t *req)
{
    if (c == NULL || req == NULL || req->url == NULL) {
        net_set_error("bad argument");
        return false;
    }

    /* The path: req->url is either a full URL or already a path. */
    const char *path = req->url;
    size_t path_len = strcspn(path, "#");
    if (path[0] != '/') {
        http_url_t u;
        if (!http_parse_url(req->url, &u)) {
            return false;
        }
        path = u.path;
        path_len = u.path_len;
        /* A full URL may name another server than the one this client was
         * opened for: the request goes there, on a new connection. */
        if (u.port != c->port || u.tls != c->tls || strcasecmp(u.host, c->host) != 0) {
            drop_connection(c);
            memcpy(c->host, u.host, sizeof(c->host));
            c->port = u.port;
            c->tls = u.tls;
            c->default_port = u.default_port;
            c->used = false;
        }
    }

    /* A connection is reusable only if the last exchange ended cleanly. */
    if (c->conn != NULL && (c->awaiting_reply || c->mode != BODY_NONE || (c->used && !c->keep_alive))) {
        drop_connection(c);
    }
    /* An idle connection may have been closed by the server meanwhile. */
    if (c->conn != NULL && c->used) {
        char probe;
        if (net_conn_recv(c->conn, &probe, 1, 0) != NET_TIMEOUT) {
            drop_connection(c);
        }
    }
    if (c->conn == NULL) {
        c->conn = net_conn_open(c->host, c->port, c->tls, c->timeout_ms);
        if (c->conn == NULL) {
            return false;
        }
    }

    const char *method = req->method;
    if (method == NULL) {
        method = (req->body_len > 0) ? "POST" : "GET";
    }
    bool sends_length = req->body_len > 0 || strcmp(method, "POST") == 0 ||
                        strcmp(method, "PUT") == 0 || strcmp(method, "PATCH") == 0;
    bool own_connection_line = req->headers != NULL && has_header_line(req->headers, "Connection");
    bool own_agent_line = req->headers != NULL && has_header_line(req->headers, "User-Agent");

    /* Request line and headers, built in buf. */
    size_t cap = sizeof(c->buf);
    int n = snprintf(c->buf, cap, "%s %.*s HTTP/1.1\r\nHost: %s", method, (int)path_len, path, c->host);
    if (n > 0 && (size_t)n < cap && !c->default_port) {
        n += snprintf(c->buf + n, cap - (size_t)n, ":%u", c->port);
    }
    if (n > 0 && (size_t)n < cap) {
        n += snprintf(c->buf + n, cap - (size_t)n, "\r\n%s", own_agent_line ? "" : "User-Agent: esp32-netkit\r\n");
    }
    if (n > 0 && (size_t)n < cap && !own_connection_line) {
        n += snprintf(c->buf + n, cap - (size_t)n, "Connection: %s\r\n", c->one_shot ? "close" : "keep-alive");
    }
    if (n > 0 && (size_t)n < cap && sends_length) {
        n += snprintf(c->buf + n, cap - (size_t)n, "Content-Length: %u\r\n", (unsigned)req->body_len);
    }
    if (n > 0 && (size_t)n < cap && req->body_len > 0) {
        n += snprintf(c->buf + n, cap - (size_t)n, "Content-Type: %s\r\n",
                      req->content_type != NULL ? req->content_type : "application/octet-stream");
    }
    if (n > 0 && (size_t)n < cap && req->headers != NULL && req->headers[0] != '\0') {
        size_t hl = strlen(req->headers);
        bool ends_crlf = hl >= 2 && memcmp(req->headers + hl - 2, "\r\n", 2) == 0;
        n += snprintf(c->buf + n, cap - (size_t)n, "%s%s", req->headers, ends_crlf ? "" : "\r\n");
    }
    if (n > 0 && (size_t)n < cap) {
        n += snprintf(c->buf + n, cap - (size_t)n, "\r\n");
    }
    if (n <= 0 || (size_t)n >= cap) {
        net_set_error("request headers too large");
        return false;
    }

    c->used = true;
    c->head_request = strcmp(method, "HEAD") == 0;
    c->mode = BODY_NONE;
    c->head_len = c->len = c->pos = 0;

    if (!net_conn_send(c->conn, c->buf, (size_t)n, c->timeout_ms) ||
        (req->body != NULL && req->body_len > 0 &&
         !net_conn_send(c->conn, req->body, req->body_len, c->timeout_ms))) {
        drop_connection(c);
        return false;
    }
    c->awaiting_reply = true;
    c->body_to_send = (req->body == NULL) ? req->body_len : 0;
    return true;
}

bool http_client_write(http_client_t *c, const void *data, size_t len)
{
    if (c == NULL || c->conn == NULL || !c->awaiting_reply || len > c->body_to_send) {
        net_set_error("no request body is expected now");
        return false;
    }
    if (!net_conn_send(c->conn, data, len, c->timeout_ms)) {
        drop_connection(c);
        return false;
    }
    c->body_to_send -= len;
    return true;
}

bool http_client_finish(http_client_t *c, http_response_t *resp)
{
    if (c == NULL || c->conn == NULL || !c->awaiting_reply) {
        net_set_error("no request was sent");
        return false;
    }
    if (c->body_to_send != 0) {
        net_set_error("the request body is not complete");
        drop_connection(c);
        return false;
    }

    int status;
    char value[32];
    for (;;) {
        /* Read until the blank line that ends the headers. */
        char *end;
        while ((end = http_find_head_end(c->buf, c->len)) == NULL) {
            if (c->len == sizeof(c->buf)) {
                net_set_error("response headers too large");
                drop_connection(c);
                return false;
            }
            int n = net_conn_recv(c->conn, c->buf + c->len, sizeof(c->buf) - c->len, c->timeout_ms);
            if (n == NET_CLOSED) {
                net_set_error("connection closed before a response arrived");
            }
            if (n <= 0) {
                drop_connection(c);
                return false;
            }
            c->len += (size_t)n;
        }
        c->head_len = (size_t)(end - c->buf) + 4;
        c->pos = c->head_len;

        /* "HTTP/1.1 200 OK" */
        if (c->head_len < 14 || memcmp(c->buf, "HTTP/1.", 7) != 0 || c->buf[8] != ' ' ||
            c->buf[9] < '1' || c->buf[9] > '9' || c->buf[10] < '0' || c->buf[10] > '9' ||
            c->buf[11] < '0' || c->buf[11] > '9') {
            net_set_error("the reply is not HTTP");
            drop_connection(c);
            return false;
        }
        status = (c->buf[9] - '0') * 100 + (c->buf[10] - '0') * 10 + (c->buf[11] - '0');

        /* 1xx replies (other than 101) announce that the real reply follows. */
        if (status >= 100 && status < 200 && status != 101) {
            memmove(c->buf, c->buf + c->head_len, c->len - c->head_len);
            c->len -= c->head_len;
            continue;
        }
        break;
    }
    c->awaiting_reply = false;

    /* May the connection be used again after this reply? */
    bool http_1_1 = c->buf[7] == '1';
    c->keep_alive = http_1_1 && !c->one_shot;
    if (http_client_header(c, "Connection", value, sizeof(value)) && strcasecmp(value, "close") == 0) {
        c->keep_alive = false;
    }

    /* How the body is delimited (RFC 9112, section 6.3). */
    long content_length = -1;
    if (http_client_header(c, "Content-Length", value, sizeof(value))) {
        char *endp;
        content_length = strtol(value, &endp, 10);
        if (endp == value || *endp != '\0' || content_length < 0) {
            net_set_error("bad Content-Length in the reply");
            drop_connection(c);
            return false;
        }
    }
    c->chunk_started = false;
    c->remaining = 0;
    if (status == 101) {
        c->mode = BODY_NONE;        /* another protocol follows, which this client does not speak */
        c->keep_alive = false;
    } else if (c->head_request || status == 204 || status == 304) {
        c->mode = BODY_NONE;
    } else if (http_client_header(c, "Transfer-Encoding", value, sizeof(value)) &&
               strcasecmp(value, "chunked") == 0) {
        c->mode = BODY_CHUNKED;
    } else if (content_length >= 0) {
        c->mode = (content_length > 0) ? BODY_LENGTH : BODY_NONE;
        c->remaining = (uint64_t)content_length;
    } else {
        c->mode = BODY_UNTIL_CLOSE;
        c->keep_alive = false;
    }

    if (resp != NULL) {
        resp->status = status;
        resp->content_length = content_length;
    }
    if (c->mode == BODY_NONE) {
        body_finished(c);
    }
    return true;
}

bool http_client_request(http_client_t *c, const http_request_t *req, http_response_t *resp)
{
    if (req != NULL && req->body == NULL && req->body_len > 0) {
        net_set_error("body_len is set but body is NULL (use http_client_begin/write/finish)");
        return false;
    }
    return http_client_begin(c, req) && http_client_finish(c, resp);
}

bool http_client_header(http_client_t *c, const char *name, char *value, size_t cap)
{
    return c != NULL && http_find_header(c->buf, c->head_len, name, value, cap);
}

const char *http_client_head(http_client_t *c, size_t *len)
{
    bool have = c != NULL && c->head_len > 0;
    if (len != NULL) {
        *len = have ? c->head_len : 0;
    }
    return have ? c->buf : NULL;
}

int http_client_read(http_client_t *c, void *buf, size_t cap)
{
    if (c == NULL || buf == NULL || cap == 0) {
        net_set_error("bad argument");
        return HTTP_ERROR;
    }
    if (c->mode == BODY_NONE) {
        return 0;
    }
    if (c->conn == NULL) {
        net_set_error("there is no HTTP body to read");
        return HTTP_ERROR;
    }

    if (c->mode == BODY_CHUNKED && c->remaining == 0) {
        char line[32];
        /* Each chunk's data is followed by CR LF. */
        if (c->chunk_started && read_line(c, line, sizeof(line)) != 0) {
            goto bad_chunk;
        }
        c->chunk_started = true;
        /* Chunk size in hex, optionally followed by ";extension". */
        if (read_line(c, line, sizeof(line)) <= 0) {
            goto bad_chunk;
        }
        char *end;
        unsigned long size = strtoul(line, &end, 16);
        if (end == line || (*end != '\0' && *end != ';' && *end != ' ')) {
            goto bad_chunk;
        }
        if (size == 0) {
            /* Last chunk: optional trailer lines, then an empty line. */
            int n;
            while ((n = read_line(c, line, sizeof(line))) > 0) {
            }
            if (n < 0) {
                goto failed;
            }
            body_finished(c);
            return 0;
        }
        c->remaining = size;
    }

    size_t want = cap;
    if (c->mode != BODY_UNTIL_CLOSE && c->remaining < want) {
        want = (size_t)c->remaining;
    }
    int n = raw_read(c, buf, want, c->timeout_ms);
    if (n == NET_CLOSED) {
        if (c->mode == BODY_UNTIL_CLOSE) {
            body_finished(c);
            return 0;
        }
        net_set_error("connection closed before the whole body arrived");
    }
    if (n <= 0) {
        goto failed;
    }
    if (c->mode != BODY_UNTIL_CLOSE) {
        c->remaining -= (uint64_t)n;
        if (c->remaining == 0 && c->mode == BODY_LENGTH) {
            body_finished(c);
        }
    }
    return n;

bad_chunk:
    net_set_error("bad chunked encoding in the reply");
failed:
    c->mode = BODY_NONE;
    drop_connection(c);
    return HTTP_ERROR;
}

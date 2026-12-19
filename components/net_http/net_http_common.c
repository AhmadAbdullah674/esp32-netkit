/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/* net_http, the part every implementation shares: URLs, message heads, and
 * the calls that are built from the client calls. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "net_http_priv.h"
#include "net_socket.h"

/* ---- URLs -------------------------------------------------------------- */

bool http_parse_url(const char *url, http_url_t *out)
{
    static const struct {
        const char *prefix;
        bool tls;
        uint16_t port;
    } schemes[] = {
        { "http://", false, 80 }, { "https://", true, 443 },
        { "ws://", false, 80 },   { "wss://", true, 443 },
    };

    if (url == NULL || out == NULL) {
        net_set_error("bad argument");
        return false;
    }
    const char *p = NULL;
    for (size_t i = 0; i < sizeof(schemes) / sizeof(schemes[0]); i++) {
        size_t n = strlen(schemes[i].prefix);
        if (strncasecmp(url, schemes[i].prefix, n) == 0) {
            p = url + n;
            out->tls = schemes[i].tls;
            out->port = schemes[i].port;
            break;
        }
    }
    if (p == NULL) {
        net_set_error("unsupported URL (use http://, https://, ws:// or wss://)");
        return false;
    }

    size_t host_len = strcspn(p, ":/?#");
    if (host_len == 0 || host_len >= sizeof(out->host)) {
        net_set_error("bad host name in URL");
        return false;
    }
    memcpy(out->host, p, host_len);
    out->host[host_len] = '\0';
    p += host_len;

    out->default_port = true;
    if (*p == ':') {
        char *end;
        long port = strtol(p + 1, &end, 10);
        if (end == p + 1 || port < 1 || port > 65535) {
            net_set_error("bad port in URL");
            return false;
        }
        out->port = (uint16_t)port;
        out->default_port = false;
        p = end;
    }

    if (*p == '/') {
        out->path = p;
        out->path_len = strcspn(p, "#");
    } else if (*p == '\0' || *p == '#') {
        out->path = "/";
        out->path_len = 1;
    } else {
        net_set_error("bad URL (put a / before the ?)");
        return false;
    }
    return true;
}

/* ---- Message heads ----------------------------------------------------- */

char *http_find_head_end(char *buf, size_t len)
{
    for (size_t i = 0; i + 4 <= len; i++) {
        if (buf[i] == '\r' && memcmp(buf + i, "\r\n\r\n", 4) == 0) {
            return buf + i;
        }
    }
    return NULL;
}

bool http_find_header(const char *head, size_t head_len, const char *name, char *value, size_t cap)
{
    if (head == NULL || name == NULL || value == NULL || cap == 0 || head_len < 4) {
        return false;
    }
    size_t name_len = strlen(name);
    const char *end = head + head_len - 2;      /* keeps the CR LF of the last header line */
    const char *line = memchr(head, '\n', head_len);
    while (line != NULL && ++line < end) {
        const char *eol = memchr(line, '\r', (size_t)(end - line));
        if (eol == NULL) {
            break;
        }
        if ((size_t)(eol - line) > name_len && line[name_len] == ':' &&
            strncasecmp(line, name, name_len) == 0) {
            const char *v = line + name_len + 1;
            while (v < eol && (*v == ' ' || *v == '\t')) {
                v++;
            }
            while (eol > v && (eol[-1] == ' ' || eol[-1] == '\t')) {
                eol--;
            }
            size_t len = (size_t)(eol - v);
            if (len >= cap) {
                return false;
            }
            memcpy(value, v, len);
            value[len] = '\0';
            return true;
        }
        line = memchr(line, '\n', (size_t)(end - line));
    }
    return false;
}

/* ---- Built from the client calls --------------------------------------- */

int http_client_read_all(http_client_t *c, void *buf, size_t cap)
{
    if (c == NULL || buf == NULL || cap == 0) {
        net_set_error("bad argument");
        return HTTP_ERROR;
    }
    char *out = buf;
    size_t total = 0;
    for (;;) {
        if (total == cap - 1) {
            /* Full: fine only if the body ends exactly here. */
            char extra;
            int n = http_client_read(c, &extra, 1);
            if (n > 0) {
                http_client_abandon(c);
                net_set_error("response body larger than the buffer");
                return HTTP_ERROR;
            }
            if (n < 0) {
                return HTTP_ERROR;
            }
            break;
        }
        int n = http_client_read(c, out + total, cap - 1 - total);
        if (n < 0) {
            return HTTP_ERROR;
        }
        if (n == 0) {
            break;
        }
        total += (size_t)n;
    }
    out[total] = '\0';
    return (int)total;
}

/* ---- One call ---------------------------------------------------------- */

static int one_shot(const http_request_t *req, void *buf, size_t cap, http_response_t *resp)
{
    if (buf == NULL || cap == 0) {
        net_set_error("bad argument");
        return HTTP_ERROR;
    }
    http_client_t *c = http_client_new(req->url, HTTP_DEFAULT_TIMEOUT_MS, true);
    if (c == NULL) {
        return HTTP_ERROR;
    }
    int n = HTTP_ERROR;
    if (http_client_request(c, req, resp)) {
        n = http_client_read_all(c, buf, cap);
    }
    http_client_close(c);
    return n;
}

int http_get(const char *url, void *buf, size_t cap, http_response_t *resp)
{
    const http_request_t req = { .method = "GET", .url = url };
    return one_shot(&req, buf, cap, resp);
}

int http_post(const char *url, const char *content_type, const void *body, size_t body_len,
              void *buf, size_t cap, http_response_t *resp)
{
    const http_request_t req = {
        .method = "POST", .url = url, .content_type = content_type, .body = body, .body_len = body_len,
    };
    return one_shot(&req, buf, cap, resp);
}

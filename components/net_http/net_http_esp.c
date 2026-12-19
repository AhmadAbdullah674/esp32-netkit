/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/*
 * net_http on Espressif's esp_http_client: the calls of net_http.h, mapped
 * onto ESP-IDF's client. Built when CONFIG_NET_HTTP_IMPL_ESPRESSIF is set
 * (menuconfig: "Kit: HTTP client"). See the Kconfig help for what differs.
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include "esp_http_client.h"
#include "lwip/sockets.h"
#include "mbedtls/ssl.h"
#include "mbedtls/x509.h"
#include "net_http_priv.h"
#include "net_socket.h"
#include "storage.h"

#define EARLIEST_VALID_TIME  1704067200     /* 2024-01-01: an unset clock is far below this */
#define HEADERS_MAX          768            /* reply headers kept for http_client_header() */
#define NAMES_MAX            128            /* names of one request's extra headers */

struct http_client {
    esp_http_client_handle_t h;
    char *ca_pem;               /* root certificate; esp_http_client keeps the pointer */
    bool tls;
    bool one_shot;
    bool used;                  /* a request was already sent */
    bool exchange;              /* request sent, reply headers not read yet */
    bool reading;               /* the reply body has not been read to its end */
    bool head_request;
    bool sized;                 /* the reply says where its body ends (length or chunks) */
    size_t body_to_send;
    char names[NAMES_MAX];      /* extra header names of the last request, each ended by 0 */
    size_t names_len;
    /* A copy of the reply headers, laid out like an HTTP head so that
     * http_find_header() can search it: "-\r\n", lines, "\r\n". */
    size_t head_len;            /* without the final "\r\n" */
    char head[HEADERS_MAX];
};

static const struct {
    const char *name;
    esp_http_client_method_t method;
} methods[] = {
    { "GET", HTTP_METHOD_GET },       { "POST", HTTP_METHOD_POST },   { "PUT", HTTP_METHOD_PUT },
    { "PATCH", HTTP_METHOD_PATCH },   { "DELETE", HTTP_METHOD_DELETE }, { "HEAD", HTTP_METHOD_HEAD },
    { "OPTIONS", HTTP_METHOD_OPTIONS },
};

static void head_reset(http_client_t *c)
{
    memcpy(c->head, "-\r\n\r\n", 5);
    c->head_len = 3;
}

/* esp_http_client reports each reply header here. */
static esp_err_t on_event(esp_http_client_event_t *e)
{
    http_client_t *c = e->user_data;
    if (e->event_id == HTTP_EVENT_ON_HEADER && e->header_key != NULL && e->header_value != NULL) {
        size_t need = strlen(e->header_key) + strlen(e->header_value) + 4;
        if (c->head_len + need + 2 <= sizeof(c->head)) {
            c->head_len += (size_t)sprintf(c->head + c->head_len, "%s: %s\r\n", e->header_key, e->header_value);
            memcpy(c->head + c->head_len, "\r\n", 2);
        }
    }
    return ESP_OK;
}

/* Say why the last step failed, as well as esp_http_client lets us know. */
static void explain(http_client_t *c, const char *otherwise)
{
    int code = 0, flags = 0;    /* code: the mbedTLS error, stored without its minus sign */
    if (c->tls && esp_http_client_get_and_clear_last_tls_error(c->h, &code, &flags) != ESP_OK) {
        if (flags & MBEDTLS_X509_BADCERT_NOT_TRUSTED) {
            net_set_error("unknown certificate issuer");
        } else if (flags & MBEDTLS_X509_BADCERT_EXPIRED) {
            net_set_error("certificate expired");
        } else if (flags & MBEDTLS_X509_BADCERT_FUTURE) {
            net_set_error("certificate is not valid yet (is the clock right?)");
        } else if (flags & MBEDTLS_X509_BADCERT_CN_MISMATCH) {
            net_set_error("certificate is for a different host");
        } else if (flags != 0) {
            net_set_errorf("certificate rejected (flags 0x%x)", (unsigned)flags);
        } else if (code == -MBEDTLS_ERR_X509_CERT_VERIFY_FAILED) {
            /* esp-tls can read the reason only from a kept certificate. */
            net_set_error("certificate not accepted (CONFIG_MBEDTLS_SSL_KEEP_PEER_CERTIFICATE=y tells why)");
        } else if (code == -MBEDTLS_ERR_SSL_CONN_EOF) {
            net_set_error("connection closed during the TLS handshake");
        } else if (code == -MBEDTLS_ERR_SSL_FATAL_ALERT_MESSAGE) {
            net_set_error("the other side refused the TLS handshake");
        } else if (code == -MBEDTLS_ERR_SSL_INVALID_RECORD || code == -MBEDTLS_ERR_SSL_DECODE_ERROR ||
                   code == -MBEDTLS_ERR_SSL_BAD_PROTOCOL_VERSION) {
            net_set_error("the other side does not speak TLS on this port");
        } else if (code != 0) {
            net_set_errorf("TLS handshake failed (-0x%04X)", (unsigned)code);
        }
        if (flags != 0 || code != 0) {
            return;
        }
    }
    int err = esp_http_client_get_errno(c->h);
    if (err == EAGAIN || err == EWOULDBLOCK) {
        net_set_error("timed out");
    } else if (err > 0) {
        net_set_error_errno(err);
    } else {
        net_set_error(otherwise);
    }
}

static void close_connection(http_client_t *c)
{
    esp_http_client_close(c->h);
    c->exchange = false;
    c->reading = false;
    c->used = false;
    c->body_to_send = 0;
}

/* The reply body has been read to its end. */
static void body_finished(http_client_t *c)
{
    c->reading = false;
    if (c->one_shot || !esp_http_client_is_persistent_connection(c->h)) {
        close_connection(c);
    }
}

http_client_t *http_client_new(const char *url, uint32_t timeout_ms, bool one_shot)
{
    http_url_t u;
    if (!http_parse_url(url, &u)) {
        return NULL;
    }
    if (strncasecmp(url, "http", 4) != 0) {
        net_set_error("unsupported URL (use http:// or https://)");
        return NULL;
    }
    http_client_t *c = calloc(1, sizeof(*c));
    if (c == NULL) {
        net_set_error("out of memory");
        return NULL;
    }
    c->tls = u.tls;
    c->one_shot = one_shot;
    head_reset(c);

    if (u.tls) {
        if (time(NULL) < EARLIEST_VALID_TIME) {
            net_set_error("the clock is not set, so certificates cannot be checked (call net_time_sync)");
            free(c);
            return NULL;
        }
        long size = storage_size(STORAGE_PATH_ROOT_CA);
        c->ca_pem = (size > 0) ? malloc((size_t)size + 1) : NULL;
        if (c->ca_pem == NULL || !storage_read_text(STORAGE_PATH_ROOT_CA, c->ca_pem, (size_t)size + 1)) {
            net_set_error("no root certificate on the board (" STORAGE_PATH_ROOT_CA ")");
            free(c->ca_pem);
            free(c);
            return NULL;
        }
    }

    const esp_http_client_config_t config = {
        .url = url,
        .cert_pem = c->ca_pem,
        .timeout_ms = (int)(timeout_ms > 0 ? timeout_ms : HTTP_DEFAULT_TIMEOUT_MS),
        .disable_auto_redirect = true,      /* as in net_http.h: redirects are reported, not followed */
        .event_handler = on_event,
        .user_data = c,
        .buffer_size = 1024,
        .buffer_size_tx = 1024,
    };
    c->h = esp_http_client_init(&config);
    if (c->h == NULL) {
        net_set_error("out of memory");
        free(c->ca_pem);
        free(c);
        return NULL;
    }
    return c;
}

http_client_t *http_client_open(const char *url, uint32_t timeout_ms)
{
    return http_client_new(url, timeout_ms, false);
}

void http_client_close(http_client_t *c)
{
    if (c != NULL) {
        esp_http_client_cleanup(c->h);      /* closes the connection too */
        free(c->ca_pem);
        free(c);
    }
}

void http_client_abandon(http_client_t *c)
{
    close_connection(c);
}

/* esp_http_client keeps headers from one request to the next; ours belong
 * to one request. Take the last request's away, then set this one's. */
static bool set_extra_headers(http_client_t *c, const char *lines)
{
    for (size_t i = 0; i < c->names_len; i += strlen(c->names + i) + 1) {
        esp_http_client_delete_header(c->h, c->names + i);
    }
    c->names_len = 0;

    while (lines != NULL && *lines != '\0') {
        const char *colon = strchr(lines, ':');
        const char *eol = strstr(lines, "\r\n");
        size_t line_len = (eol != NULL) ? (size_t)(eol - lines) : strlen(lines);
        if (colon == NULL || colon >= lines + line_len || colon == lines) {
            net_set_error("bad extra header line (expected \"Name: value\\r\\n\")");
            return false;
        }
        size_t name_len = (size_t)(colon - lines);
        const char *value = colon + 1;
        while (value < lines + line_len && *value == ' ') {
            value++;
        }
        size_t value_len = (size_t)(lines + line_len - value);
        char text[160];
        if (c->names_len + name_len + 1 > sizeof(c->names) || value_len >= sizeof(text)) {
            net_set_error("request headers too large");
            return false;
        }
        char *name = c->names + c->names_len;
        memcpy(name, lines, name_len);
        name[name_len] = '\0';
        c->names_len += name_len + 1;
        memcpy(text, value, value_len);
        text[value_len] = '\0';
        if (esp_http_client_set_header(c->h, name, text) != ESP_OK) {
            net_set_error("out of memory");
            return false;
        }
        lines = (eol != NULL) ? eol + 2 : NULL;
    }
    return true;
}

bool http_client_begin(http_client_t *c, const http_request_t *req)
{
    if (c == NULL || req == NULL || req->url == NULL) {
        net_set_error("bad argument");
        return false;
    }
    const char *method = req->method;
    if (method == NULL) {
        method = (req->body_len > 0) ? "POST" : "GET";
    }
    int m = -1;
    for (size_t i = 0; i < sizeof(methods) / sizeof(methods[0]); i++) {
        if (strcmp(method, methods[i].name) == 0) {
            m = (int)methods[i].method;
        }
    }
    if (m < 0) {
        net_set_error("method not supported by the Espressif implementation");
        return false;
    }

    /* A connection is reusable only if the last exchange ended cleanly ... */
    if (c->exchange || c->reading) {
        close_connection(c);
    }
    /* ... and the server has not closed it meanwhile. */
    int fd = c->used ? esp_http_client_get_socket(c->h) : -1;
    if (fd >= 0) {
        char probe;
        int r = recv(fd, &probe, 1, MSG_PEEK | MSG_DONTWAIT);
        if (r >= 0 || (errno != EAGAIN && errno != EWOULDBLOCK)) {
            close_connection(c);
        }
    }

    if (esp_http_client_set_url(c->h, req->url) != ESP_OK ||
        esp_http_client_set_method(c->h, (esp_http_client_method_t)m) != ESP_OK) {
        net_set_error("bad URL");
        return false;
    }
    if (!set_extra_headers(c, req->headers)) {
        return false;
    }
    if (req->body_len > 0) {
        esp_http_client_set_header(c->h, "Content-Type",
                                   req->content_type != NULL ? req->content_type : "application/octet-stream");
    } else {
        esp_http_client_delete_header(c->h, "Content-Type");
    }
    if (c->one_shot) {
        esp_http_client_set_header(c->h, "Connection", "close");
    }

    head_reset(c);
    c->head_request = m == HTTP_METHOD_HEAD;
    /* esp_http_client_open() always made a new connection in ESP-IDF v6.0
     * (v6.0.3 connects only when the client is not connected), so a request
     * on the connection we already have is sent with the two calls that
     * esp_http_client_open() makes after connecting. */
    bool ok;
    if (c->used && esp_http_client_get_socket(c->h) >= 0) {
        ok = esp_http_client_prepare(c->h) == ESP_OK &&
             esp_http_client_request_send(c->h, (int)req->body_len) == ESP_OK;
    } else {
        ok = esp_http_client_open(c->h, (int)req->body_len) == ESP_OK;
    }
    if (!ok) {
        explain(c, "could not connect");
        close_connection(c);
        return false;
    }
    c->used = true;
    c->exchange = true;
    c->body_to_send = req->body_len;
    if (req->body != NULL && req->body_len > 0) {
        return http_client_write(c, req->body, req->body_len);
    }
    return true;
}

bool http_client_write(http_client_t *c, const void *data, size_t len)
{
    if (c == NULL || !c->exchange || len > c->body_to_send) {
        net_set_error("no request body is expected now");
        return false;
    }
    const char *p = data;
    while (len > 0) {
        int n = esp_http_client_write(c->h, p, (int)len);
        if (n <= 0) {
            explain(c, "connection closed while sending");
            close_connection(c);
            return false;
        }
        p += n;
        len -= (size_t)n;
        c->body_to_send -= (size_t)n;
    }
    return true;
}

bool http_client_finish(http_client_t *c, http_response_t *resp)
{
    if (c == NULL || !c->exchange) {
        net_set_error("no request was sent");
        return false;
    }
    if (c->body_to_send != 0) {
        net_set_error("the request body is not complete");
        close_connection(c);
        return false;
    }
    /* Interim replies (100 Continue and the like) are read past. */
    int status;
    do {
        int64_t r = esp_http_client_fetch_headers(c->h);
        if (r < 0) {
            if (r == -ESP_ERR_HTTP_EAGAIN) {
                net_set_error("timed out");
            } else {
                explain(c, "connection closed before a response arrived");
            }
            close_connection(c);
            return false;
        }
        status = esp_http_client_get_status_code(c->h);
    } while (status >= 100 && status < 200 && status != 101);
    c->exchange = false;

    long content_length = -1;
    char value[24];
    if (http_client_header(c, "Content-Length", value, sizeof(value))) {
        content_length = strtol(value, NULL, 10);
    }
    c->sized = content_length >= 0 || http_client_header(c, "Transfer-Encoding", value, sizeof(value));
    if (resp != NULL) {
        resp->status = status;
        resp->content_length = content_length;
    }
    c->reading = !(c->head_request || status == 204 || status == 304 || content_length == 0);
    if (!c->reading) {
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
    return c != NULL && http_find_header(c->head, c->head_len + 2, name, value, cap);
}

/* Espressif's client does not keep the reply as it came: this is the copy
 * made for http_client_header(), with "-" where the status line was. */
const char *http_client_head(http_client_t *c, size_t *len)
{
    bool have = c != NULL && c->head_len > 3;
    if (len != NULL) {
        *len = have ? c->head_len + 2 : 0;
    }
    return have ? c->head : NULL;
}

int http_client_read(http_client_t *c, void *buf, size_t cap)
{
    if (c == NULL || buf == NULL || cap == 0) {
        net_set_error("bad argument");
        return HTTP_ERROR;
    }
    if (!c->reading) {
        return 0;
    }
    int n = esp_http_client_read(c->h, buf, (int)cap);
    if (n > 0) {
        return n;
    }
    /* 0: the end of the body, or the end of the connection. A body without
     * a length or chunks ends with the connection. */
    if (n == 0 && (!c->sized || esp_http_client_is_complete_data_received(c->h))) {
        body_finished(c);
        return 0;
    }
    if (n == -ESP_ERR_HTTP_EAGAIN) {
        net_set_error("timed out");
    } else {
        net_set_error("connection closed before the whole body arrived");
    }
    close_connection(c);
    return HTTP_ERROR;
}

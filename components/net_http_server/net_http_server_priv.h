/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/* Shared between the two builds of net_http_server (net_http_server.c, the
 * kit's own, and net_http_server_esp.c, on Espressif's esp_http_server):
 * the parts that do not depend on who reads the request. All of it is
 * static, so each build carries only what it calls. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "net_socket.h"

/* HTTP_PRIV: an ordinary function of the file that includes this header.
 * HTTP_PRIV_INLINE: one that becomes part of its caller in every build, so
 * that the kit's server is the same size as before the code moved here;
 * call it from one place only. */
#define HTTP_PRIV         static __attribute__((unused))
#define HTTP_PRIV_INLINE  static inline __attribute__((always_inline))

HTTP_PRIV const char *http_status_text(int status)
{
    switch (status) {
    case 200: return "OK";
    case 201: return "Created";
    case 204: return "No Content";
    case 301: return "Moved Permanently";
    case 302: return "Found";
    case 304: return "Not Modified";
    case 400: return "Bad Request";
    case 401: return "Unauthorized";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 408: return "Request Timeout";
    case 411: return "Length Required";
    case 431: return "Request Header Fields Too Large";
    case 500: return "Internal Server Error";
    case 503: return "Service Unavailable";
    default:  return "-";
    }
}

/* Does a route's path ("/status", or "/files/" followed by "*") cover path? */
HTTP_PRIV bool http_path_matches(const char *pattern, const char *path)
{
    size_t n = strlen(pattern);
    if (n > 0 && pattern[n - 1] == '*') {
        return strncmp(pattern, path, n - 1) == 0;
    }
    return strcmp(pattern, path) == 0;
}

HTTP_PRIV int http_hex_digit(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    c |= 0x20;
    return (c >= 'a' && c <= 'f') ? c - 'a' + 10 : -1;
}

/* One value of a query string ("on=1&level=3"), decoded.
 * False if absent or longer than cap - 1. */
HTTP_PRIV_INLINE bool http_query_param(const char *query, const char *name, char *value, size_t cap)
{
    size_t name_len = strlen(name);
    for (const char *p = query; *p != '\0';) {
        size_t pair_len = strcspn(p, "&");
        if (pair_len >= name_len && strncmp(p, name, name_len) == 0 &&
            (pair_len == name_len || p[name_len] == '=')) {
            const char *v = p + name_len + (pair_len > name_len ? 1 : 0);
            const char *end = p + pair_len;
            size_t n = 0;
            while (v < end) {
                char c = *v++;
                if (c == '+') {
                    c = ' ';
                } else if (c == '%' && end - v >= 2 && http_hex_digit(v[0]) >= 0 && http_hex_digit(v[1]) >= 0) {
                    c = (char)(http_hex_digit(v[0]) * 16 + http_hex_digit(v[1]));
                    v += 2;
                }
                if (n + 1 >= cap) {
                    return false;
                }
                value[n++] = c;
            }
            if (cap == 0) {
                return false;
            }
            value[n] = '\0';
            return true;
        }
        p += pair_len;
        if (*p == '&') {
            p++;
        }
    }
    return false;
}

/*
 * Write the status line and headers of a reply into head.
 *   chunked         the body follows in chunks (no length is known)
 *   content_length  of the body, or -1 to leave the header out
 *   close           tell the client that the connection ends after this reply
 *   headers         extra header lines, each ending in "\r\n", or NULL
 * Returns the length, or 0 if they do not fit.
 */
HTTP_PRIV_INLINE size_t http_format_head(char *head, size_t cap, int status, const char *content_type,
                                         bool chunked, long content_length, bool close, const char *headers)
{
    int n = snprintf(head, cap, "HTTP/1.1 %d %s\r\n", status, http_status_text(status));
    if (n > 0 && (size_t)n < cap && content_type != NULL) {
        n += snprintf(head + n, cap - (size_t)n, "Content-Type: %s\r\n", content_type);
    }
    if (n > 0 && (size_t)n < cap && chunked) {
        n += snprintf(head + n, cap - (size_t)n, "Transfer-Encoding: chunked\r\n");
    } else if (n > 0 && (size_t)n < cap && content_length >= 0) {
        n += snprintf(head + n, cap - (size_t)n, "Content-Length: %ld\r\n", content_length);
    }
    if (n > 0 && (size_t)n < cap && close) {
        n += snprintf(head + n, cap - (size_t)n, "Connection: close\r\n");
    }
    if (n > 0 && (size_t)n < cap) {
        n += snprintf(head + n, cap - (size_t)n, "%s\r\n", headers != NULL ? headers : "");
    }
    if (n <= 0 || (size_t)n >= cap) {
        net_set_error("reply headers too large");
        return 0;
    }
    return (size_t)n;
}

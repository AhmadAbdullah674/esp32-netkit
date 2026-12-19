/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

#include "net_conn.h"

#include <stdlib.h>

#include "net_tls.h"

struct net_conn {
    net_sock_t sock;    /* plain TCP, when tls == NULL */
    net_tls_t *tls;
};

net_conn_t *net_conn_open(const char *host, uint16_t port, bool use_tls, uint32_t timeout_ms)
{
    net_conn_t *conn = calloc(1, sizeof(*conn));
    if (conn == NULL) {
        net_set_error("out of memory");
        return NULL;
    }
    conn->sock = NET_SOCK_INVALID;
    if (use_tls) {
        conn->tls = net_tls_open(host, port, timeout_ms);
    } else {
        conn->sock = net_tcp_connect(host, port, timeout_ms);
    }
    if (conn->tls == NULL && conn->sock == NET_SOCK_INVALID) {
        free(conn);
        return NULL;
    }
    return conn;
}

net_conn_t *net_conn_open_alpn(const char *host, uint16_t port, const char *protocol, uint32_t timeout_ms)
{
    net_conn_t *conn = calloc(1, sizeof(*conn));
    if (conn == NULL) {
        net_set_error("out of memory");
        return NULL;
    }
    conn->sock = NET_SOCK_INVALID;
    conn->tls = net_tls_open_alpn(host, port, protocol, timeout_ms);
    if (conn->tls == NULL) {
        free(conn);
        return NULL;
    }
    return conn;
}

net_conn_t *net_conn_accept(net_sock_t sock, bool use_tls, uint32_t timeout_ms)
{
    net_conn_t *conn = calloc(1, sizeof(*conn));
    if (conn == NULL) {
        net_set_error("out of memory");
        net_close(sock);
        return NULL;
    }
    conn->sock = sock;
    if (use_tls) {
        conn->sock = NET_SOCK_INVALID;      /* net_tls_accept owns it now */
        conn->tls = net_tls_accept(sock, timeout_ms);
        if (conn->tls == NULL) {
            free(conn);
            return NULL;
        }
    }
    return conn;
}

bool net_conn_send(net_conn_t *conn, const void *data, size_t len, uint32_t timeout_ms)
{
    if (conn == NULL) {
        net_set_error("not connected");
        return false;
    }
    return conn->tls != NULL ? net_tls_send(conn->tls, data, len, timeout_ms)
                             : net_tcp_send(conn->sock, data, len, timeout_ms);
}

int net_conn_send_some(net_conn_t *conn, const void *data, size_t len)
{
    if (conn == NULL) {
        net_set_error("not connected");
        return NET_ERROR;
    }
    return conn->tls != NULL ? net_tls_send_some(conn->tls, data, len)
                             : net_tcp_send_some(conn->sock, data, len);
}

int net_conn_recv(net_conn_t *conn, void *buf, size_t cap, uint32_t timeout_ms)
{
    if (conn == NULL) {
        net_set_error("not connected");
        return NET_ERROR;
    }
    return conn->tls != NULL ? net_tls_recv(conn->tls, buf, cap, timeout_ms)
                             : net_tcp_recv(conn->sock, buf, cap, timeout_ms);
}

int net_conn_wait(net_conn_t *conn, int what, uint32_t timeout_ms)
{
    if (conn == NULL) {
        net_set_error("not connected");
        return -1;
    }
    return conn->tls != NULL ? net_tls_wait(conn->tls, what, timeout_ms)
                             : net_wait(conn->sock, what, timeout_ms);
}

void net_conn_close(net_conn_t *conn)
{
    if (conn == NULL) {
        return;
    }
    net_tls_close(conn->tls);
    net_close(conn->sock);
    free(conn);
}

bool net_conn_is_tls(const net_conn_t *conn)
{
    return conn != NULL && conn->tls != NULL;
}

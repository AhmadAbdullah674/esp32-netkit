/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/*
 * net_socket - DNS lookup, TCP and UDP.
 *
 * Thin layer over the standard (BSD) socket calls, adding what they lack:
 * a timeout on every call, "send everything or fail", and failure reasons
 * in plain words. IPv4 only. Current implementation: lwIP on ESP-IDF.
 *
 * The network must be up first (net_wifi_connect), except for the loopback
 * address 127.0.0.1, which only needs net_stack_init().
 *
 * A socket may be used by one task at a time.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef int net_sock_t;

#define NET_SOCK_INVALID  (-1)

/* Results of the receive calls, besides a byte count. */
#define NET_CLOSED    0     /* TCP: the other side closed the connection */
#define NET_ERROR    (-1)   /* see net_last_error() */
#define NET_TIMEOUT  (-2)   /* nothing arrived in time; the socket is still usable */

#define NET_IP_TEXT_LEN  16 /* "255.255.255.255" + 0 */

/* Start the TCP/IP stack. net_wifi does this itself; call it directly only
 * to use 127.0.0.1 without Wi-Fi. Harmless to call again. */
bool net_stack_init(void);

/* Why the last call in this task failed, e.g. "connection refused",
 * "host not found", "timed out". */
const char *net_last_error(void);

/* For the other net_ components: record why a call failed.
 * net_set_error() keeps the pointer, so pass a string constant.
 * net_set_errorf() formats into a per-task buffer (up to 95 characters). */
void net_set_error(const char *text);
void net_set_errorf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
/* The same from a socket error number (errno), e.g. ECONNREFUSED. */
void net_set_error_errno(int err);

/* What net_wait() waits for. Both together: for either of them. */
#define NET_READABLE  1     /* data, or the end of the connection, has arrived */
#define NET_WRITABLE  2     /* there is room for data to send */

/* Wait until a socket can be read or written. Returns NET_READABLE,
 * NET_WRITABLE or both, 0 after timeout_ms, -1 on error. Unlike the other
 * calls, this one may run while another task uses the socket. */
int net_wait(net_sock_t sock, int what, uint32_t timeout_ms);

/* Look up a host name (or parse a dotted address) into "a.b.c.d". */
bool net_resolve(const char *host, char *ip, size_t cap);

/* Close any socket from this file. NET_SOCK_INVALID is ignored. */
void net_close(net_sock_t sock);

/* ---- TCP: connecting out (client) -------------------------------------- */

/* Resolve host and connect. Returns NET_SOCK_INVALID on failure, including
 * when the connection is not up within timeout_ms. */
net_sock_t net_tcp_connect(const char *host, uint16_t port, uint32_t timeout_ms);

/* Send all len bytes. Returns false on error or if they could not all be
 * handed to the network stack within timeout_ms. */
bool net_tcp_send(net_sock_t sock, const void *data, size_t len, uint32_t timeout_ms);

/* Send as much as there is room for now, without waiting. Returns the
 * number of bytes taken, 0 if there is no room (then wait for NET_WRITABLE),
 * or NET_ERROR. */
int net_tcp_send_some(net_sock_t sock, const void *data, size_t len);

/* Receive whatever has arrived, up to cap bytes.
 * Returns the byte count, NET_CLOSED, NET_TIMEOUT or NET_ERROR. */
int net_tcp_recv(net_sock_t sock, void *buf, size_t cap, uint32_t timeout_ms);

/* Receive exactly len bytes. Returns false on close, error or timeout. */
bool net_tcp_recv_all(net_sock_t sock, void *buf, size_t len, uint32_t timeout_ms);

/* Tell the other side that no more data will be sent, while still being
 * able to receive its reply. */
bool net_tcp_finish_sending(net_sock_t sock);

/* ---- TCP: accepting connections (server on this device) ---------------- */

/* Listen on a port of this device. backlog is how many connections may
 * wait to be accepted. */
net_sock_t net_tcp_listen(uint16_t port, int backlog);

/* Wait for the next incoming connection. Returns its socket, or
 * NET_SOCK_INVALID after timeout_ms or on error. peer_ip may be NULL. */
net_sock_t net_tcp_accept(net_sock_t listener, char *peer_ip, size_t ip_cap, uint32_t timeout_ms);

/* ---- UDP --------------------------------------------------------------- */

/* Open a UDP socket. local_port 0 lets the system pick one (usual for a
 * sender); a fixed port is for receiving on a known port. */
net_sock_t net_udp_open(uint16_t local_port);

/* Send one datagram. UDP does not confirm delivery: true means it was
 * handed to the network. Keep len at or below 1472 to avoid fragmentation. */
bool net_udp_send_to(net_sock_t sock, const char *host, uint16_t port, const void *data, size_t len);

/* Receive one datagram (cut to cap bytes if longer).
 * Returns the byte count, NET_TIMEOUT or NET_ERROR.
 * from_ip and from_port may be NULL. */
int net_udp_recv_from(net_sock_t sock, void *buf, size_t cap,
                      char *from_ip, size_t ip_cap, uint16_t *from_port, uint32_t timeout_ms);

#ifdef __cplusplus
}
#endif

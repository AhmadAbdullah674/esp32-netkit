/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/* net_socket implementation on lwIP's BSD socket interface (ESP-IDF). */

#include "net_socket.h"

#include <errno.h>
#include <stdarg.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/select.h>
#include <unistd.h>

#include "esp_netif.h"
#include "esp_timer.h"
#include "lwip/inet.h"
#include "lwip/netdb.h"
#include "lwip/sockets.h"

/* The longest wait given to lwIP at once. It counts the milliseconds in 32
 * bits with a sign, so OSAL_WAIT_FOREVER, for one, is too much for it. */
#define WAIT_PIECE_MS  (24 * 60 * 60 * 1000)

/* Each task has its own "last error". */
static __thread const char *t_error = "";
static __thread char t_error_buf[96];

static void set_error(const char *text)
{
    t_error = text;
}

static void set_error_from(int err)
{
    switch (err) {
    case ECONNREFUSED: t_error = "connection refused"; break;
    case ECONNRESET:
    case ECONNABORTED: t_error = "connection reset by the other side"; break;
    case EHOSTUNREACH:
    case ENETUNREACH:  t_error = "host unreachable"; break;
    case ETIMEDOUT:    t_error = "timed out"; break;
    case ENOTCONN:
    case EPIPE:        t_error = "not connected"; break;
    case EADDRINUSE:   t_error = "port already in use"; break;
    case ENOMEM:
    case ENOBUFS:      t_error = "out of memory"; break;
    case ENFILE:
    case EMFILE:       t_error = "too many open sockets"; break;
    case EBADF:        t_error = "not an open socket"; break;
    default:
        snprintf(t_error_buf, sizeof(t_error_buf), "socket error %d", err);
        t_error = t_error_buf;
        break;
    }
}

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

/* Wait until fd can be read or written (NET_READABLE, NET_WRITABLE).
 * Returns what it is ready for, 0 when the deadline has passed, -1 on error. */
static int wait_ready(int fd, int what, int64_t deadline_ms)
{
    for (;;) {
        int64_t left = deadline_ms - now_ms();
        if (left < 0) {
            left = 0;
        }
        bool last = left <= WAIT_PIECE_MS;
        if (!last) {
            left = WAIT_PIECE_MS;
        }
        struct timeval tv = { .tv_sec = (long)(left / 1000), .tv_usec = (long)(left % 1000) * 1000 };
        fd_set readable, writable;
        FD_ZERO(&readable);
        FD_ZERO(&writable);
        if (what & NET_READABLE) {
            FD_SET(fd, &readable);
        }
        if (what & NET_WRITABLE) {
            FD_SET(fd, &writable);
        }
        /* lwIP's own select. The one named select() is ESP-IDF's, for all
         * kinds of files: it allocates memory on every call, and fails
         * when there is none. */
        int rc = lwip_select(fd + 1, &readable, &writable, NULL, &tv);
        if (rc < 0) {
            set_error_from(errno);
            return -1;
        }
        if (rc > 0) {
            return (FD_ISSET(fd, &readable) ? NET_READABLE : 0) | (FD_ISSET(fd, &writable) ? NET_WRITABLE : 0);
        }
        if (last) {
            return 0;
        }
    }
}

static bool set_nonblocking(int fd)
{
    int flags = fcntl(fd, F_GETFL, 0);
    return flags >= 0 && fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0;
}

/* Send small writes at once instead of holding them back to merge with
 * later ones (Nagle's algorithm). The protocols here write a header and
 * then a body; held back, the body would wait for the other side's
 * delayed acknowledgement, up to 200 ms. */
static void send_without_delay(int fd)
{
    int yes = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &yes, sizeof(yes));
}

/* Host name or dotted address to an IPv4 socket address. */
static bool lookup(const char *host, uint16_t port, struct sockaddr_in *out)
{
    if (host == NULL || host[0] == '\0') {
        set_error("no host given");
        return false;
    }
    const struct addrinfo hints = { .ai_family = AF_INET, .ai_socktype = SOCK_STREAM };
    struct addrinfo *res = NULL;
    if (getaddrinfo(host, NULL, &hints, &res) != 0 || res == NULL) {
        set_error("host not found");
        return false;
    }
    memcpy(out, res->ai_addr, sizeof(*out));
    out->sin_port = htons(port);
    freeaddrinfo(res);
    return true;
}

void net_set_error_errno(int err)
{
    set_error_from(err);
}

void net_set_error(const char *text)
{
    t_error = (text != NULL) ? text : "";
}

void net_set_errorf(const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    vsnprintf(t_error_buf, sizeof(t_error_buf), fmt, args);
    va_end(args);
    t_error = t_error_buf;
}

int net_wait(net_sock_t sock, int what, uint32_t timeout_ms)
{
    if (sock < 0 || (what & (NET_READABLE | NET_WRITABLE)) == 0) {
        set_error("bad argument");
        return -1;
    }
    return wait_ready(sock, what, now_ms() + timeout_ms);
}

bool net_stack_init(void)
{
    esp_err_t err = esp_netif_init();
    return err == ESP_OK || err == ESP_ERR_INVALID_STATE;   /* INVALID_STATE: already started */
}

const char *net_last_error(void)
{
    return t_error;
}

bool net_resolve(const char *host, char *ip, size_t cap)
{
    struct sockaddr_in addr;
    if (ip == NULL || cap < NET_IP_TEXT_LEN) {
        set_error("buffer too small");
        return false;
    }
    if (!lookup(host, 0, &addr)) {
        return false;
    }
    inet_ntoa_r(addr.sin_addr, ip, cap);
    return true;
}

void net_close(net_sock_t sock)
{
    if (sock >= 0) {
        close(sock);
    }
}

/* ---- TCP client -------------------------------------------------------- */

net_sock_t net_tcp_connect(const char *host, uint16_t port, uint32_t timeout_ms)
{
    struct sockaddr_in addr;
    int64_t deadline = now_ms() + timeout_ms;
    if (!lookup(host, port, &addr)) {
        return NET_SOCK_INVALID;
    }

    int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd < 0) {
        set_error_from(errno);
        return NET_SOCK_INVALID;
    }
    if (!set_nonblocking(fd)) {
        set_error_from(errno);
        close(fd);
        return NET_SOCK_INVALID;
    }
    send_without_delay(fd);

    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        if (errno != EINPROGRESS) {
            set_error_from(errno);
            close(fd);
            return NET_SOCK_INVALID;
        }
        int ready = wait_ready(fd, NET_WRITABLE, deadline);
        if (ready == 0) {
            set_error("timed out");
        }
        if (ready <= 0) {
            close(fd);
            return NET_SOCK_INVALID;
        }
        int so_error = 0;
        socklen_t len = sizeof(so_error);
        getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_error, &len);
        if (so_error != 0) {
            /* A closed port answers with a reset. */
            if (so_error == ECONNRESET) {
                set_error("connection refused");
            } else {
                set_error_from(so_error);
            }
            close(fd);
            return NET_SOCK_INVALID;
        }
    }
    return fd;
}

int net_tcp_send_some(net_sock_t sock, const void *data, size_t len)
{
    if (sock < 0 || data == NULL || len == 0) {
        set_error("bad argument");
        return NET_ERROR;
    }
    int n = send(sock, data, len, 0);
    if (n >= 0) {
        return n;
    }
    if (errno == EAGAIN || errno == EWOULDBLOCK) {
        return 0;
    }
    set_error_from(errno);
    return NET_ERROR;
}

bool net_tcp_send(net_sock_t sock, const void *data, size_t len, uint32_t timeout_ms)
{
    const uint8_t *p = data;
    int64_t deadline = now_ms() + timeout_ms;
    if (sock < 0 || (data == NULL && len > 0)) {
        set_error("bad argument");
        return false;
    }
    while (len > 0) {
        int n = net_tcp_send_some(sock, p, len);
        if (n < 0) {
            return false;
        }
        if (n > 0) {
            p += n;
            len -= (size_t)n;
            continue;
        }
        /* The stack's send buffer is full: wait for room. */
        int ready = wait_ready(sock, NET_WRITABLE, deadline);
        if (ready == 0) {
            set_error("timed out");
        }
        if (ready <= 0) {
            return false;
        }
    }
    return true;
}

int net_tcp_recv(net_sock_t sock, void *buf, size_t cap, uint32_t timeout_ms)
{
    int64_t deadline = now_ms() + timeout_ms;
    if (sock < 0 || buf == NULL || cap == 0) {
        set_error("bad argument");
        return NET_ERROR;
    }
    for (;;) {
        int n = recv(sock, buf, cap, 0);
        if (n > 0) {
            return n;
        }
        if (n == 0) {
            return NET_CLOSED;
        }
        if (errno != EAGAIN && errno != EWOULDBLOCK) {
            set_error_from(errno);
            return NET_ERROR;
        }
        int ready = wait_ready(sock, NET_READABLE, deadline);
        if (ready == 0) {
            set_error("timed out");
            return NET_TIMEOUT;
        }
        if (ready < 0) {
            return NET_ERROR;
        }
    }
}

bool net_tcp_recv_all(net_sock_t sock, void *buf, size_t len, uint32_t timeout_ms)
{
    uint8_t *p = buf;
    int64_t deadline = now_ms() + timeout_ms;
    while (len > 0) {
        int64_t left = deadline - now_ms();
        int n = net_tcp_recv(sock, p, len, left > 0 ? (uint32_t)left : 0);
        if (n == NET_CLOSED) {
            set_error("connection closed by the other side");
        }
        if (n <= 0) {
            return false;
        }
        p += n;
        len -= (size_t)n;
    }
    return true;
}

bool net_tcp_finish_sending(net_sock_t sock)
{
    if (sock < 0 || shutdown(sock, SHUT_WR) != 0) {
        set_error_from(sock < 0 ? EBADF : errno);
        return false;
    }
    return true;
}

/* ---- TCP server -------------------------------------------------------- */

net_sock_t net_tcp_listen(uint16_t port, int backlog)
{
    int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd < 0) {
        set_error_from(errno);
        return NET_SOCK_INVALID;
    }
    int yes = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));

    struct sockaddr_in addr = { .sin_family = AF_INET, .sin_port = htons(port) };
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0 ||
        listen(fd, backlog > 0 ? backlog : 1) != 0 || !set_nonblocking(fd)) {
        set_error_from(errno);
        close(fd);
        return NET_SOCK_INVALID;
    }
    return fd;
}

net_sock_t net_tcp_accept(net_sock_t listener, char *peer_ip, size_t ip_cap, uint32_t timeout_ms)
{
    int64_t deadline = now_ms() + timeout_ms;
    if (listener < 0) {
        set_error("bad argument");
        return NET_SOCK_INVALID;
    }
    for (;;) {
        struct sockaddr_in peer;
        socklen_t len = sizeof(peer);
        int fd = accept(listener, (struct sockaddr *)&peer, &len);
        if (fd >= 0) {
            if (!set_nonblocking(fd)) {
                set_error_from(errno);
                close(fd);
                return NET_SOCK_INVALID;
            }
            send_without_delay(fd);
            if (peer_ip != NULL && ip_cap >= NET_IP_TEXT_LEN) {
                inet_ntoa_r(peer.sin_addr, peer_ip, ip_cap);
            }
            return fd;
        }
        if (errno != EAGAIN && errno != EWOULDBLOCK) {
            set_error_from(errno);
            return NET_SOCK_INVALID;
        }
        int ready = wait_ready(listener, NET_READABLE, deadline);
        if (ready == 0) {
            set_error("timed out");
        }
        if (ready <= 0) {
            return NET_SOCK_INVALID;
        }
    }
}

/* ---- UDP --------------------------------------------------------------- */

net_sock_t net_udp_open(uint16_t local_port)
{
    int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (fd < 0) {
        set_error_from(errno);
        return NET_SOCK_INVALID;
    }
    struct sockaddr_in addr = { .sin_family = AF_INET, .sin_port = htons(local_port) };
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0 || !set_nonblocking(fd)) {
        set_error_from(errno);
        close(fd);
        return NET_SOCK_INVALID;
    }
    return fd;
}

bool net_udp_send_to(net_sock_t sock, const char *host, uint16_t port, const void *data, size_t len)
{
    struct sockaddr_in addr;
    if (sock < 0 || (data == NULL && len > 0)) {
        set_error("bad argument");
        return false;
    }
    if (!lookup(host, port, &addr)) {
        return false;
    }
    int n = sendto(sock, data, len, 0, (struct sockaddr *)&addr, sizeof(addr));
    if (n != (int)len) {
        set_error_from(n < 0 ? errno : EMSGSIZE);
        return false;
    }
    return true;
}

int net_udp_recv_from(net_sock_t sock, void *buf, size_t cap,
                      char *from_ip, size_t ip_cap, uint16_t *from_port, uint32_t timeout_ms)
{
    int64_t deadline = now_ms() + timeout_ms;
    if (sock < 0 || buf == NULL || cap == 0) {
        set_error("bad argument");
        return NET_ERROR;
    }
    for (;;) {
        struct sockaddr_in peer;
        socklen_t len = sizeof(peer);
        int n = recvfrom(sock, buf, cap, 0, (struct sockaddr *)&peer, &len);
        if (n >= 0) {
            if (from_ip != NULL && ip_cap >= NET_IP_TEXT_LEN) {
                inet_ntoa_r(peer.sin_addr, from_ip, ip_cap);
            }
            if (from_port != NULL) {
                *from_port = ntohs(peer.sin_port);
            }
            return n;
        }
        if (errno != EAGAIN && errno != EWOULDBLOCK) {
            set_error_from(errno);
            return NET_ERROR;
        }
        int ready = wait_ready(sock, NET_READABLE, deadline);
        if (ready == 0) {
            set_error("timed out");
            return NET_TIMEOUT;
        }
        if (ready < 0) {
            return NET_ERROR;
        }
    }
}

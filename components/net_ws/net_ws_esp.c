/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/*
 * net_ws on Espressif's WebSocket transport: ws_connect() and the calls on
 * the connections it makes, mapped onto ESP-IDF's tcp_transport
 * (esp_transport_ws on the TCP or TLS transport). Built when
 * CONFIG_NET_WS_IMPL_ESPRESSIF is set (menuconfig: "Kit: WebSocket client").
 * See the Kconfig help for what differs.
 *
 * Connections made by ws_attach() (the HTTP server's) keep the kit's
 * framing in net_ws.c; every public call here first looks at the kind of
 * ws_t it was given (net_ws_priv.h).
 *
 * What the transport does and does not do, as read in ESP-IDF v6.0.3
 * (tcp_transport/transport_ws.c), and how this file deals with it:
 *
 * - One call sends one whole frame, and masks the caller's bytes in place.
 *   Data is therefore copied into our buffer and sent from there, and a
 *   message larger than the buffer goes out as several fragments.
 * - A read that times out in the middle of a frame's header fails (in
 *   v6.0, one in the middle of the payload also made the transport forget
 *   where it was). We wait for the socket to be readable with the
 *   caller's timeout, and only then read with the connection's timeout.
 * - Told to handle control frames itself, it throws away the close code.
 *   We ask for the control frames and answer them here.
 */
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "esp_tls.h"
#include "esp_transport.h"
#include "esp_transport_ssl.h"
#include "esp_transport_tcp.h"
#include "esp_transport_ws.h"
#include "lwip/sockets.h"
#include "mbedtls/ssl.h"
#include "mbedtls/x509.h"
#include "net_http.h"
#include "net_socket.h"
#include "net_ws_priv.h"
#include "osal.h"
#include "storage.h"

#define EARLIEST_VALID_TIME  1704067200     /* 2024-01-01: an unset clock is far below this */
#define CONTROL_MAX          125            /* longest payload of a close, ping or pong */
#define CLOSE_WAIT_MS        2000

#define OP_CONTINUATION  WS_TRANSPORT_OPCODES_CONT
#define OP_CLOSE         WS_TRANSPORT_OPCODES_CLOSE
#define OP_PING          WS_TRANSPORT_OPCODES_PING
#define OP_PONG          WS_TRANSPORT_OPCODES_PONG

/* A ws_t made by ws_connect(). */
typedef struct {
    uint8_t kind;               /* WS_KIND_TRANSPORT; first in every kind of ws_t */
    bool closed;                /* closed by the other side, or failed */
    bool close_sent;
    uint16_t close_code;
    unsigned pongs;
    uint32_t timeout_ms;
    esp_transport_handle_t t;       /* the WebSocket transport ... */
    esp_transport_handle_t base;    /* ... and the TCP or TLS transport under it */
    char *ca_pem;               /* root certificate; the TLS transport keeps the pointer */

    /* Receiving: the data frame being read. */
    uint32_t rx_left;           /* payload bytes not yet read */
    bool rx_fin;                /* this frame is the last of its message */
    bool rx_open;               /* a message has begun and not ended */
    uint8_t rx_type;

    /* Sending. */
    bool tx_started;            /* a frame of the message has gone out, and it was not the last */
    uint8_t tx_type;            /* of the message begun with ws_send_begin() */
    uint32_t tx_left;           /* ws_send_begin(): bytes still to come from the caller */
    size_t tx_fill;             /* bytes waiting in tx */
    uint8_t tx[WS_TX_BUFFER];
} tws_t;

static bool is_kit(const ws_t *ws)
{
    return ws == NULL || *(const uint8_t *)ws == WS_KIND_KIT;
}

static uint32_t ms_left(uint64_t deadline)
{
    uint64_t now = osal_time_ms();
    return now < deadline ? (uint32_t)(deadline - now) : 0;
}

/* Say why the last step failed, as well as the transport lets us know. */
static void explain(tws_t *w, const char *otherwise)
{
    int err = esp_transport_get_errno(w->t);
    int code = 0, flags = 0;    /* code: the mbedTLS error, stored without its minus sign */
    esp_err_t last = esp_tls_get_and_clear_last_error(esp_transport_get_error_handle(w->t), &code, &flags);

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
    } else if (last == ESP_ERR_ESP_TLS_CANNOT_RESOLVE_HOSTNAME) {
        net_set_error("host not found");
    } else if (last == ESP_ERR_ESP_TLS_CONNECTION_TIMEOUT) {
        net_set_error("timed out");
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
        net_set_errorf("TLS failed (-0x%04X)", (unsigned)code);
    } else if (err == EAGAIN || err == EWOULDBLOCK) {
        net_set_error("timed out");
    } else if (err > 0) {
        net_set_error_errno(err);
    } else {
        net_set_error(otherwise);
    }
}

/* ---- Sending ----------------------------------------------------------- */

/* Send one frame. data must be memory we may write to: the transport masks
 * it in place (and puts it back afterwards). */
static bool send_frame(tws_t *w, int opcode, bool fin, uint8_t *data, size_t len)
{
    if (fin) {
        opcode |= WS_TRANSPORT_OPCODES_FIN;
    }
    int n = esp_transport_ws_send_raw(w->t, (ws_transport_opcodes_t)opcode, (char *)data, (int)len,
                                      (int)w->timeout_ms);
    if (n == (int)len) {
        return true;        /* for an empty frame, 0 is also what a timeout gives; the next call will tell */
    }
    w->closed = true;
    w->tx_left = 0;
    if (n == 0) {
        net_set_error("timed out");
    } else {
        explain(w, "connection closed while sending");
    }
    return false;
}

/* Send what is waiting in tx as one frame of the message in progress. */
static bool send_tx(tws_t *w, uint8_t type, bool last)
{
    size_t n = w->tx_fill;
    w->tx_fill = 0;
    if (!send_frame(w, w->tx_started ? OP_CONTINUATION : type, last, w->tx, n)) {
        return false;
    }
    w->tx_started = !last;
    return true;
}

/* Send data as frames of at most the buffer's size; the final one ends the
 * message if last is set. */
static bool send_pieces(tws_t *w, uint8_t type, const uint8_t *p, size_t len, bool last)
{
    do {
        size_t n = len < sizeof(w->tx) ? len : sizeof(w->tx);
        if (n > 0) {
            memcpy(w->tx, p, n);
        }
        w->tx_fill = n;
        p += n;
        len -= n;
        if (!send_tx(w, type, last && len == 0)) {
            return false;
        }
    } while (len > 0);
    return true;
}

/* May a new message begin? */
static bool can_begin(tws_t *w, bool continuing, const void *data, size_t len)
{
    if (w->closed || (data == NULL && len > 0)) {
        net_set_error("the WebSocket is closed");
        return false;
    }
    if (w->tx_left != 0 || (w->tx_started && !continuing)) {
        net_set_error("the previous message is not complete");
        return false;
    }
    return true;
}

bool ws_send_begin(ws_t *ws, ws_type_t type, size_t total_len)
{
    if (is_kit(ws)) {
        return kit_ws_send_begin(ws, type, total_len);
    }
    tws_t *w = (tws_t *)ws;
    if (!can_begin(w, false, NULL, 0)) {
        return false;
    }
    w->tx_type = (uint8_t)type;
    w->tx_left = (uint32_t)total_len;
    w->tx_fill = 0;
    return total_len > 0 || send_tx(w, w->tx_type, true);
}

bool ws_send_part(ws_t *ws, const void *data, size_t len)
{
    if (is_kit(ws)) {
        return kit_ws_send_part(ws, data, len);
    }
    tws_t *w = (tws_t *)ws;
    const uint8_t *p = data;
    if (w->closed || (data == NULL && len > 0)) {
        net_set_error("the WebSocket is closed");
        return false;
    }
    if (len > w->tx_left) {
        net_set_error("more data than the message length given");
        return false;
    }
    while (len > 0) {
        size_t n = sizeof(w->tx) - w->tx_fill;
        if (n > len) {
            n = len;
        }
        memcpy(w->tx + w->tx_fill, p, n);
        w->tx_fill += n;
        w->tx_left -= (uint32_t)n;
        p += n;
        len -= n;
        /* A full buffer goes out as a fragment; the message's last bytes end it. */
        if ((w->tx_fill == sizeof(w->tx) || w->tx_left == 0) && !send_tx(w, w->tx_type, w->tx_left == 0)) {
            return false;
        }
    }
    return true;
}

bool ws_send(ws_t *ws, ws_type_t type, const void *data, size_t len)
{
    if (is_kit(ws)) {
        return kit_ws_send(ws, type, data, len);
    }
    tws_t *w = (tws_t *)ws;
    return can_begin(w, false, data, len) && send_pieces(w, (uint8_t)type, data, len, true);
}

bool ws_send_text(ws_t *ws, const char *text)
{
    return ws_send(ws, WS_TEXT, text, text != NULL ? strlen(text) : 0);
}

bool ws_send_binary(ws_t *ws, const void *data, size_t len)
{
    return ws_send(ws, WS_BINARY, data, len);
}

bool ws_send_fragment(ws_t *ws, ws_type_t type, const void *data, size_t len, bool last)
{
    if (is_kit(ws)) {
        return kit_ws_send_fragment(ws, type, data, len, last);
    }
    tws_t *w = (tws_t *)ws;
    return can_begin(w, true, data, len) && send_pieces(w, (uint8_t)type, data, len, last);
}

bool ws_ping(ws_t *ws)
{
    if (is_kit(ws)) {
        return kit_ws_ping(ws);
    }
    tws_t *w = (tws_t *)ws;
    if (w->closed) {
        net_set_error("the WebSocket is closed or in the middle of a message");
        return false;
    }
    return send_frame(w, OP_PING, true, NULL, 0);
}

/* ---- Receiving --------------------------------------------------------- */

/* A read gave n <= 0 although data was there to read. Returns WS_CLOSED or
 * WS_ERROR. */
static int recv_failed(tws_t *w, int n)
{
    w->closed = true;
    if (n == 0) {
        /* The transport has now lost its place in the frame. */
        net_set_error("timed out in the middle of a message");
        return WS_ERROR;
    }
    int err = esp_transport_get_errno(w->t);
    int code = 0;       /* the mbedTLS error, stored without its minus sign */
    esp_err_t last = esp_tls_get_and_clear_last_error(esp_transport_get_error_handle(w->t), &code, NULL);
    /* The other side just hung up: the transport notes a connection that
     * was closed, and over TLS one that ended without a TLS goodbye is an
     * error of its own. */
    if (last == ESP_ERR_ESP_TLS_TCP_CLOSED_FIN || code == -MBEDTLS_ERR_SSL_CONN_EOF) {
        w->close_code = 1006;
        net_set_error("connection closed");
        return WS_CLOSED;
    }
    if (code != 0) {
        net_set_errorf("TLS failed (-0x%04X)", (unsigned)code);
    } else if (err > 0) {
        net_set_error_errno(err);
    } else {
        net_set_error("connection failed");
    }
    return WS_ERROR;
}

static int protocol_error(tws_t *w)
{
    uint8_t code[2] = { 0x03, 0xEA };       /* 1002: protocol error */
    send_frame(w, OP_CLOSE, true, code, sizeof(code));
    w->closed = true;
    w->close_code = 1002;
    net_set_error("the other side broke the WebSocket protocol");
    return WS_ERROR;
}

/* Read the next frame's header, and as much of its payload as fits in the
 * room given. Control frames are handled here. Returns 1 when a data frame
 * has begun (*stored bytes of it are in dst), 0 after a control frame, or
 * WS_TIMEOUT, WS_CLOSED, WS_ERROR. Call only when data is there to read. */
static int next_frame(tws_t *w, uint8_t *dst, size_t room, size_t *stored)
{
    /* The transport puts a masked frame's 4-byte key into the buffer it is
     * given, however short that is. */
    uint8_t small[4];
    uint8_t *into = room >= sizeof(small) ? dst : small;
    int n = esp_transport_read(w->t, (char *)into, (int)room, (int)w->timeout_ms);
    ws_transport_opcodes_t opcode = esp_transport_ws_get_read_opcode(w->t);
    int len = esp_transport_ws_get_read_payload_len(w->t);
    bool fin = esp_transport_ws_get_fin_flag(w->t);
    if (n < 0) {
        /* A length of 2 GB or more is negative to the transport, which then
         * reports it like a failed read. */
        if (opcode != WS_TRANSPORT_OPCODES_NONE && len < 0) {
            w->closed = true;
            net_set_error("message too large (2 GB or more)");
            return WS_ERROR;
        }
        return recv_failed(w, n);
    }
    if (opcode == WS_TRANSPORT_OPCODES_NONE) {
        return WS_TIMEOUT;                  /* no frame after all */
    }
    if (n > len) {
        return protocol_error(w);
    }
    if (n == 0 && len > 0) {
        return recv_failed(w, 0);
    }

    if (opcode >= OP_CLOSE) {
        uint8_t payload[CONTROL_MAX];
        if (!fin || len > CONTROL_MAX) {
            return protocol_error(w);
        }
        memcpy(payload, into, (size_t)n);
        for (int have = n; have < len; have += n) {
            n = esp_transport_read(w->t, (char *)payload + have, len - have, (int)w->timeout_ms);
            if (n <= 0) {
                return recv_failed(w, n);
            }
        }
        switch (opcode) {
        case OP_PING:
            return send_frame(w, OP_PONG, true, payload, (size_t)len) ? 0 : WS_ERROR;
        case OP_PONG:
            w->pongs++;
            return 0;
        case OP_CLOSE:
            w->close_code = (len >= 2) ? (uint16_t)((payload[0] << 8) | payload[1]) : 1005;
            if (!w->close_sent) {
                send_frame(w, OP_CLOSE, true, payload, len >= 2 ? 2 : 0);
            }
            w->closed = true;
            net_set_error("closed by the other side");
            return WS_CLOSED;
        default:
            return protocol_error(w);
        }
    }

    if (opcode == OP_CONTINUATION ? !w->rx_open
                                  : (w->rx_open || (opcode != WS_TRANSPORT_OPCODES_TEXT &&
                                                    opcode != WS_TRANSPORT_OPCODES_BINARY))) {
        return protocol_error(w);
    }
    if (opcode != OP_CONTINUATION) {
        w->rx_type = (uint8_t)opcode;
        w->rx_open = true;
    }
    if (into != dst) {
        memcpy(dst, into, (size_t)n);
    }
    w->rx_left = (uint32_t)(len - n);
    w->rx_fin = fin;
    *stored = (size_t)n;
    return 1;
}

int ws_recv(ws_t *ws, void *buf, size_t cap, ws_msg_t *msg, uint32_t timeout_ms)
{
    if (is_kit(ws)) {
        return kit_ws_recv(ws, buf, cap, msg, timeout_ms);
    }
    tws_t *w = (tws_t *)ws;
    if (buf == NULL || cap == 0 || msg == NULL) {
        net_set_error("bad argument");
        return WS_ERROR;
    }
    if (w->closed) {
        net_set_error("the WebSocket is closed");
        return w->close_code != 0 ? WS_CLOSED : WS_ERROR;
    }

    uint64_t deadline = osal_time_ms() + timeout_ms;
    uint8_t *out = buf;
    size_t got = 0;
    bool final = false;
    while (got < cap) {
        /* Wait here, with the caller's time: a read inside a frame must not time out. */
        int ready = esp_transport_poll_read(w->t, (int)ms_left(deadline));
        if (ready < 0) {
            return recv_failed(w, ERR_TCP_TRANSPORT_CONNECTION_FAILED);
        }
        if (ready == 0) {
            if (got > 0) {
                break;
            }
            return WS_TIMEOUT;
        }
        if (w->rx_left == 0) {
            size_t n = 0;
            int r = next_frame(w, out + got, cap - got, &n);
            if (r == WS_TIMEOUT && got > 0) {
                break;
            }
            if (r < 0) {
                return r;
            }
            if (r == 0) {
                continue;               /* a ping, pong: nothing for the caller */
            }
            got += n;
        } else {
            size_t want = cap - got;
            if (want > w->rx_left) {
                want = w->rx_left;
            }
            int n = esp_transport_read(w->t, (char *)out + got, (int)want, (int)w->timeout_ms);
            if (n <= 0) {
                return recv_failed(w, n);
            }
            got += (size_t)n;
            w->rx_left -= (uint32_t)n;
        }
        if (w->rx_left == 0 && w->rx_fin) {
            final = true;
            break;
        }
    }
    if (final) {
        w->rx_open = false;
    }
    msg->type = (ws_type_t)w->rx_type;
    msg->final = final;
    return (int)got;
}

unsigned ws_pong_count(const ws_t *ws)
{
    if (is_kit(ws)) {
        return kit_ws_pong_count(ws);
    }
    return ((const tws_t *)ws)->pongs;
}

int ws_close_code(const ws_t *ws)
{
    if (is_kit(ws)) {
        return kit_ws_close_code(ws);
    }
    return ((const tws_t *)ws)->close_code;
}

/* ---- Opening and closing ----------------------------------------------- */

static void destroy(tws_t *w)
{
    if (w->t != NULL) {
        esp_transport_close(w->t);          /* closes the connection under it */
        esp_transport_destroy(w->t);
    }
    if (w->base != NULL) {
        esp_transport_destroy(w->base);
    }
    free(w->ca_pem);
    free(w);
}

/* The root certificate, from storage, for the TLS transport. */
static bool load_root_ca(tws_t *w)
{
    if (time(NULL) < EARLIEST_VALID_TIME) {
        net_set_error("the clock is not set, so certificates cannot be checked (call net_time_sync)");
        return false;
    }
    long size = storage_size(STORAGE_PATH_ROOT_CA);
    w->ca_pem = (size > 0) ? malloc((size_t)size + 1) : NULL;
    if (w->ca_pem == NULL || !storage_read_text(STORAGE_PATH_ROOT_CA, w->ca_pem, (size_t)size + 1)) {
        net_set_error("no root certificate on the board (" STORAGE_PATH_ROOT_CA ")");
        return false;
    }
    /* For text (PEM), the length includes the 0 at the end. */
    esp_transport_ssl_set_cert_data(w->base, w->ca_pem, (int)strlen(w->ca_pem));   /* it adds 1 for the final 0 */
    return true;
}

ws_t *ws_connect(const char *url, const char *headers, uint32_t timeout_ms)
{
    http_url_t u;
    if (!http_parse_url(url, &u)) {
        return NULL;
    }
    if (timeout_ms == 0) {
        timeout_ms = HTTP_DEFAULT_TIMEOUT_MS;
    }
    tws_t *w = calloc(1, sizeof(*w));
    char *path = malloc(u.path_len + 1);
    if (w == NULL || path == NULL) {
        net_set_error("out of memory");
        free(w);
        free(path);
        return NULL;
    }
    memcpy(path, u.path, u.path_len);
    path[u.path_len] = '\0';
    w->kind = WS_KIND_TRANSPORT;
    w->timeout_ms = timeout_ms;

    w->base = u.tls ? esp_transport_ssl_init() : esp_transport_tcp_init();
    w->t = (w->base != NULL) ? esp_transport_ws_init(w->base) : NULL;
    const esp_transport_ws_config_t config = {
        .ws_path = path,
        .headers = headers,
        .propagate_control_frames = true,       /* see the top of this file */
    };
    bool ok = w->t != NULL && esp_transport_ws_set_config(w->t, &config) == ESP_OK;
    free(path);                                 /* the transport has made its own copy */
    if (!ok) {
        net_set_error("out of memory");
        destroy(w);
        return NULL;
    }
    if (u.tls && !load_root_ca(w)) {
        destroy(w);
        return NULL;
    }

    /* 0 is success; a redirect comes back as its status code. */
    if (esp_transport_connect(w->t, u.host, u.port, (int)timeout_ms) != 0) {
        int status = esp_transport_ws_get_upgrade_request_status(w->t);
        if (status == 101) {
            net_set_error("the server's WebSocket handshake reply is wrong");
        } else if (status > 0) {
            net_set_errorf("the server refused the WebSocket (status %d)", status);
        } else if (status < 0) {
            net_set_error("the reply is not HTTP");
        } else {
            explain(w, "connection closed before a response arrived");
        }
        destroy(w);
        return NULL;
    }

    /* Each frame is written as a header and then its data. Without this the
     * data would wait for the other side to acknowledge the header. */
    int fd = esp_transport_get_socket(w->t);
    int one = 1;
    if (fd >= 0) {
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    }
    return (ws_t *)w;
}

void ws_close(ws_t *ws)
{
    if (is_kit(ws)) {
        kit_ws_close(ws);
        return;
    }
    tws_t *w = (tws_t *)ws;
    /* In the middle of a message there is no clean goodbye: the other side
     * would take it for a broken message either way. */
    if (!w->closed && w->tx_left == 0) {
        uint8_t code[2] = { 0x03, 0xE8 };       /* 1000: normal */
        w->close_sent = true;
        if (send_frame(w, OP_CLOSE, true, code, sizeof(code))) {
            /* Wait for the other side's close, dropping any data still on its way. */
            uint64_t deadline = osal_time_ms() + CLOSE_WAIT_MS;
            uint8_t scratch[32];
            ws_msg_t msg;
            while (ws_recv(ws, scratch, sizeof(scratch), &msg, ms_left(deadline)) >= 0) {
            }
        }
    }
    destroy(w);
}

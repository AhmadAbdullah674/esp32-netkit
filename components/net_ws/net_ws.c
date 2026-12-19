/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/* net_ws implementation: WebSocket framing (RFC 6455) and the client handshake.
 *
 * With CONFIG_NET_WS_IMPL_ESPRESSIF the client is in net_ws_esp.c instead,
 * and the functions here serve only the connections made by ws_attach(),
 * under kit_ names (see net_ws_priv.h). */

#define NET_WS_KIT_SOURCE
#include "net_ws_priv.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "esp_random.h"
#include "mbedtls/base64.h"
#include "net_conn.h"
#include "net_http.h"
#include "net_socket.h"
#include "osal.h"
#include "psa/crypto.h"

/* Frame types ("opcodes") besides WS_TEXT and WS_BINARY. */
#define OP_CONTINUATION  0x0
#define OP_CLOSE         0x8
#define OP_PING          0x9
#define OP_PONG          0xA

#define HEAD_MAX         14     /* longest frame header: 2 bytes, 8 for the length, 4 for the mask */
#define CONTROL_MAX      125    /* longest payload of a close, ping or pong */
#define CLOSE_WAIT_MS    2000

struct ws {
#if CONFIG_NET_WS_IMPL_ESPRESSIF
    uint8_t kind;           /* WS_KIND_KIT; first in every kind of ws_t (net_ws_priv.h) */
#endif
    ws_io_t io;
    bool client;            /* a client masks what it sends and receives unmasked frames */
    bool closed;            /* closed by the other side, or failed */
    bool close_sent;
    uint16_t close_code;
    unsigned pongs;
    uint32_t timeout_ms;

    /* Receiving: the header of the next frame, as far as it has arrived,
     * and the payload of a control frame. */
    uint8_t rx_head[HEAD_MAX];
    uint8_t rx_head_len;
    uint8_t rx_control[CONTROL_MAX];
    uint8_t rx_control_len;

    /* Receiving: the data frame being read. */
    uint32_t rx_left;       /* payload bytes not yet read */
    uint32_t rx_off;        /* payload bytes read, for unmasking */
    uint8_t rx_mask[4];
    bool rx_masked;
    bool rx_fin;            /* this frame is the last of its message */
    bool rx_open;           /* a message has begun and not ended */
    uint8_t rx_type;

    /* Sending: the data frame being written. */
    uint32_t tx_left;       /* payload bytes still to come from the caller */
    uint32_t tx_off;
    uint8_t tx_mask[4];
    bool tx_open;           /* a message sent in fragments has begun and not ended */
    size_t tx_fill;         /* bytes waiting in tx */
    uint8_t tx[WS_TX_BUFFER];
};

static void xor_mask(uint8_t *p, size_t n, const uint8_t mask[4], uint32_t *off)
{
    uint32_t o = *off;
    for (size_t i = 0; i < n; i++) {
        p[i] ^= mask[(o + i) & 3];
    }
    *off = o + (uint32_t)n;
}

static uint32_t ms_left(uint64_t deadline)
{
    uint64_t now = osal_time_ms();
    return now < deadline ? (uint32_t)(deadline - now) : 0;
}

/* ---- Sending ----------------------------------------------------------- */

static bool send_control(ws_t *ws, uint8_t opcode, const uint8_t *payload, size_t len)
{
    uint8_t frame[2 + 4 + CONTROL_MAX];
    size_t n = 0;
    frame[n++] = 0x80 | opcode;
    frame[n++] = (uint8_t)len | (ws->client ? 0x80 : 0);
    if (ws->client) {
        esp_fill_random(frame + n, 4);
        n += 4;
    }
    if (len > 0) {
        memcpy(frame + n, payload, len);
    }
    if (ws->client) {
        uint32_t off = 0;
        xor_mask(frame + n, len, frame + n - 4, &off);
    }
    return ws->io.send(ws->io.ctx, frame, n + len, ws->timeout_ms);
}

static bool flush(ws_t *ws)
{
    if (ws->tx_fill == 0) {
        return true;
    }
    bool ok = ws->io.send(ws->io.ctx, ws->tx, ws->tx_fill, ws->timeout_ms);
    ws->tx_fill = 0;
    if (!ok) {
        ws->closed = true;
        ws->tx_left = 0;
    }
    return ok;
}

/* Write a data frame's header into tx. Its payload follows through ws_send_part(). */
static bool frame_begin(ws_t *ws, uint8_t opcode, bool fin, size_t len)
{
    if (ws == NULL || ws->closed) {
        net_set_error("the WebSocket is closed");
        return false;
    }
    if (ws->tx_left != 0) {
        net_set_error("the previous message is not complete");
        return false;
    }
    uint8_t *p = ws->tx;
    uint8_t mask_bit = ws->client ? 0x80 : 0;
    size_t n = 0;
    p[n++] = (fin ? 0x80 : 0) | opcode;
    if (len < 126) {
        p[n++] = mask_bit | (uint8_t)len;
    } else if (len <= 0xFFFF) {
        p[n++] = mask_bit | 126;
        p[n++] = (uint8_t)(len >> 8);
        p[n++] = (uint8_t)len;
    } else {
        p[n++] = mask_bit | 127;
        memset(p + n, 0, 4);
        n += 4;
        p[n++] = (uint8_t)(len >> 24);
        p[n++] = (uint8_t)(len >> 16);
        p[n++] = (uint8_t)(len >> 8);
        p[n++] = (uint8_t)len;
    }
    if (ws->client) {
        esp_fill_random(ws->tx_mask, 4);
        memcpy(p + n, ws->tx_mask, 4);
        n += 4;
    }
    ws->tx_fill = n;
    ws->tx_left = (uint32_t)len;
    ws->tx_off = 0;
    return len > 0 || flush(ws);
}

bool ws_send_part(ws_t *ws, const void *data, size_t len)
{
    const uint8_t *p = data;
    if (ws == NULL || ws->closed || (data == NULL && len > 0)) {
        net_set_error("the WebSocket is closed");
        return false;
    }
    if (len > ws->tx_left) {
        net_set_error("more data than the message length given");
        return false;
    }
    while (len > 0) {
        /* A server sends data as it is: large pieces go out without a copy. */
        if (!ws->client && ws->tx_fill == 0 && len >= sizeof(ws->tx)) {
            ws->tx_left -= (uint32_t)len;
            if (!ws->io.send(ws->io.ctx, p, len, ws->timeout_ms)) {
                ws->closed = true;
                ws->tx_left = 0;
                return false;
            }
            return true;
        }
        size_t n = sizeof(ws->tx) - ws->tx_fill;
        if (n > len) {
            n = len;
        }
        memcpy(ws->tx + ws->tx_fill, p, n);
        if (ws->client) {
            xor_mask(ws->tx + ws->tx_fill, n, ws->tx_mask, &ws->tx_off);
        }
        ws->tx_fill += n;
        ws->tx_left -= (uint32_t)n;
        p += n;
        len -= n;
        if ((ws->tx_fill == sizeof(ws->tx) || ws->tx_left == 0) && !flush(ws)) {
            return false;
        }
    }
    return true;
}

bool ws_send_begin(ws_t *ws, ws_type_t type, size_t total_len)
{
    if (ws != NULL && ws->tx_open) {
        net_set_error("the previous message is not complete");
        return false;
    }
    return frame_begin(ws, (uint8_t)type, true, total_len);
}

bool ws_send(ws_t *ws, ws_type_t type, const void *data, size_t len)
{
    return ws_send_begin(ws, type, len) && ws_send_part(ws, data, len);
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
    if (ws == NULL) {
        net_set_error("the WebSocket is closed");
        return false;
    }
    if (!frame_begin(ws, ws->tx_open ? OP_CONTINUATION : (uint8_t)type, last, len) ||
        !ws_send_part(ws, data, len)) {
        return false;
    }
    ws->tx_open = !last;
    return true;
}

bool ws_ping(ws_t *ws)
{
    if (ws == NULL || ws->closed || ws->tx_left != 0) {
        net_set_error("the WebSocket is closed or in the middle of a message");
        return false;
    }
    if (!send_control(ws, OP_PING, NULL, 0)) {
        ws->closed = true;      /* part of it may be out: nothing can follow */
        return false;
    }
    return true;
}

/* ---- Receiving --------------------------------------------------------- */

/* The connection has ended: n is what io.recv returned. */
static int connection_ended(ws_t *ws, int n)
{
    ws->closed = true;
    if (n == NET_CLOSED) {
        ws->close_code = 1006;
        net_set_error("connection closed");
        return WS_CLOSED;
    }
    return WS_ERROR;
}

/* Fill buf up to want bytes; *have of them are there already. If the time
 * runs out first, what has arrived stays for the next call.
 * Returns 1, WS_TIMEOUT, WS_CLOSED or WS_ERROR. */
static int collect(ws_t *ws, uint8_t *buf, uint8_t *have, size_t want, uint64_t deadline)
{
    while (*have < want) {
        int n = ws->io.recv(ws->io.ctx, buf + *have, want - *have, ms_left(deadline));
        if (n == NET_TIMEOUT) {
            return WS_TIMEOUT;
        }
        if (n <= 0) {
            return connection_ended(ws, n);
        }
        *have += (uint8_t)n;
    }
    return 1;
}

static int protocol_error(ws_t *ws)
{
    static const uint8_t code[2] = { 0x03, 0xEA };     /* 1002: protocol error */
    send_control(ws, OP_CLOSE, code, sizeof(code));
    ws->closed = true;
    ws->close_code = 1002;
    net_set_error("the other side broke the WebSocket protocol");
    return WS_ERROR;
}

/* Read the next frame header. Control frames are handled here.
 * Returns 1 when a data frame has begun, 0 after a control frame,
 * or WS_TIMEOUT, WS_CLOSED, WS_ERROR. */
static int next_frame(ws_t *ws, uint64_t deadline)
{
    const uint8_t *h = ws->rx_head;
    int r = collect(ws, ws->rx_head, &ws->rx_head_len, 2, deadline);
    if (r < 0) {
        return r;
    }
    uint8_t opcode = h[0] & 0x0F;
    bool fin = (h[0] & 0x80) != 0;
    bool masked = (h[1] & 0x80) != 0;
    uint32_t len = h[1] & 0x7F;
    bool control = opcode >= 0x8;

    /* No extensions are in use, a client's frames are masked, a server's are not,
     * and control frames are short and whole. */
    if ((h[0] & 0x70) != 0 || masked == ws->client || (control && (!fin || len > CONTROL_MAX))) {
        return protocol_error(ws);
    }
    /* A length of 126 or more follows in 2 or 8 bytes, then the mask. */
    size_t long_len = (len == 126) ? 2 : (len == 127) ? 8 : 0;
    size_t head_len = 2 + long_len + (masked ? 4 : 0);
    if ((r = collect(ws, ws->rx_head, &ws->rx_head_len, head_len, deadline)) < 0) {
        return r;
    }
    if (long_len == 8 && (h[2] | h[3] | h[4] | h[5]) != 0) {
        ws->closed = true;
        net_set_error("message too large (4 GB or more)");
        return WS_ERROR;
    }
    if (long_len > 0) {
        len = 0;
        for (size_t i = 2; i < 2 + long_len; i++) {
            len = (len << 8) | h[i];
        }
    }
    if (control && (r = collect(ws, ws->rx_control, &ws->rx_control_len, len, deadline)) < 0) {
        return r;
    }
    if (masked) {
        memcpy(ws->rx_mask, h + head_len - 4, 4);
    }
    ws->rx_off = 0;
    ws->rx_head_len = 0;        /* all of it has arrived: what comes next is another header */
    ws->rx_control_len = 0;

    if (control) {
        uint8_t *payload = ws->rx_control;
        if (masked) {
            xor_mask(payload, len, ws->rx_mask, &ws->rx_off);
        }
        switch (opcode) {
        case OP_PING:
            if (ws->tx_left == 0 && !send_control(ws, OP_PONG, payload, len)) {
                ws->closed = true;
                return WS_ERROR;
            }
            return 0;
        case OP_PONG:
            ws->pongs++;
            return 0;
        case OP_CLOSE:
            ws->close_code = (len >= 2) ? (uint16_t)((payload[0] << 8) | payload[1]) : 1005;
            if (!ws->close_sent && ws->tx_left == 0) {
                send_control(ws, OP_CLOSE, payload, len >= 2 ? 2 : 0);
            }
            ws->closed = true;
            net_set_error("closed by the other side");
            return WS_CLOSED;
        default:
            return protocol_error(ws);
        }
    }

    if (opcode == OP_CONTINUATION ? !ws->rx_open
                                  : (ws->rx_open || (opcode != WS_TEXT && opcode != WS_BINARY))) {
        return protocol_error(ws);
    }
    if (opcode != OP_CONTINUATION) {
        ws->rx_type = opcode;
        ws->rx_open = true;
    }
    ws->rx_left = len;
    ws->rx_fin = fin;
    ws->rx_masked = masked;
    return 1;
}

int ws_recv(ws_t *ws, void *buf, size_t cap, ws_msg_t *msg, uint32_t timeout_ms)
{
    if (ws == NULL || buf == NULL || cap == 0 || msg == NULL) {
        net_set_error("bad argument");
        return WS_ERROR;
    }
    if (ws->closed) {
        net_set_error("the WebSocket is closed");
        return ws->close_code != 0 ? WS_CLOSED : WS_ERROR;
    }

    uint64_t deadline = osal_time_ms() + timeout_ms;
    uint8_t *out = buf;
    size_t got = 0;
    bool final = false;
    for (;;) {
        if (ws->rx_left == 0) {
            int r = next_frame(ws, deadline);
            if (r == WS_TIMEOUT && got > 0) {
                break;
            }
            if (r < 0) {
                return r;
            }
            if (r == 0) {
                continue;               /* a ping, pong: nothing for the caller */
            }
            if (ws->rx_left == 0) {     /* a data frame without data */
                if (ws->rx_fin) {
                    final = true;
                    break;
                }
                continue;
            }
        }
        if (got == cap) {
            break;
        }
        size_t want = cap - got;
        if (want > ws->rx_left) {
            want = ws->rx_left;
        }
        int n = ws->io.recv(ws->io.ctx, out + got, want, ms_left(deadline));
        if (n == NET_TIMEOUT) {
            if (got > 0) {
                break;
            }
            return WS_TIMEOUT;
        }
        if (n <= 0) {
            return connection_ended(ws, n);
        }
        if (ws->rx_masked) {
            xor_mask(out + got, (size_t)n, ws->rx_mask, &ws->rx_off);
        }
        got += (size_t)n;
        ws->rx_left -= (uint32_t)n;
        if (ws->rx_left == 0 && ws->rx_fin) {
            final = true;
            break;
        }
    }
    if (final) {
        ws->rx_open = false;
    }
    msg->type = (ws_type_t)ws->rx_type;
    msg->final = final;
    return (int)got;
}

unsigned ws_pong_count(const ws_t *ws)
{
    return ws != NULL ? ws->pongs : 0;
}

int ws_close_code(const ws_t *ws)
{
    return ws != NULL ? ws->close_code : 0;
}

/* ---- Opening and closing ----------------------------------------------- */

ws_t *ws_attach(const ws_io_t *io, bool is_client, uint32_t timeout_ms)
{
    if (io == NULL || io->recv == NULL || io->send == NULL) {
        net_set_error("bad argument");
        return NULL;
    }
    ws_t *ws = calloc(1, sizeof(*ws));
    if (ws == NULL) {
        net_set_error("out of memory");
        return NULL;
    }
    ws->io = *io;
    ws->client = is_client;
    ws->timeout_ms = timeout_ms;
    return ws;
}

void ws_close(ws_t *ws)
{
    if (ws == NULL) {
        return;
    }
    if (!ws->closed && ws->tx_left == 0) {
        static const uint8_t code[2] = { 0x03, 0xE8 };     /* 1000: normal */
        ws->close_sent = true;
        if (send_control(ws, OP_CLOSE, code, sizeof(code))) {
            /* Wait for the other side's close, dropping any data still on its way. */
            uint64_t deadline = osal_time_ms() + CLOSE_WAIT_MS;
            uint8_t scratch[32];
            ws_msg_t msg;
            while (ws_recv(ws, scratch, sizeof(scratch), &msg, ms_left(deadline)) >= 0) {
            }
        }
    }
    if (ws->io.close != NULL) {
        ws->io.close(ws->io.ctx);
    }
    free(ws);
}

bool ws_accept_key(const char *key, char accept[WS_ACCEPT_LEN])
{
    /* RFC 6455: SHA-1 of the key followed by this fixed text, in base64. */
    static const char guid[] = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    char text[24 + sizeof(guid)];
    uint8_t hash[20];
    size_t hash_len = 0, out_len = 0;

    if (key == NULL || accept == NULL || strlen(key) != 24) {
        return false;
    }
    memcpy(text, key, 24);
    memcpy(text + 24, guid, sizeof(guid));
    return psa_crypto_init() == PSA_SUCCESS &&
           psa_hash_compute(PSA_ALG_SHA_1, (const uint8_t *)text, sizeof(text) - 1,
                            hash, sizeof(hash), &hash_len) == PSA_SUCCESS &&
           mbedtls_base64_encode((unsigned char *)accept, WS_ACCEPT_LEN, &out_len, hash, sizeof(hash)) == 0;
}

/* ---- Client ------------------------------------------------------------ */

#if !CONFIG_NET_WS_IMPL_ESPRESSIF

static int client_recv(void *ctx, void *buf, size_t cap, uint32_t timeout_ms)
{
    return net_conn_recv(ctx, buf, cap, timeout_ms);
}

static bool client_send(void *ctx, const void *data, size_t len, uint32_t timeout_ms)
{
    return net_conn_send(ctx, data, len, timeout_ms);
}

static void client_close(void *ctx)
{
    net_conn_close(ctx);
}

/* The opening handshake: an HTTP GET that asks to switch protocols, and
 * the server's reply. The send buffer is free until the first message, so
 * both are held there. */
static bool client_handshake(ws_t *ws, net_conn_t *conn, const http_url_t *u, const char *headers)
{
    char *head = (char *)ws->tx;
    size_t cap = sizeof(ws->tx);

    /* The key is 16 random bytes. The server must answer with a value
     * derived from it, which shows that it understood the request as a
     * WebSocket one. */
    uint8_t random[16];
    char key[25], port[8] = "", expected[WS_ACCEPT_LEN], value[40];
    size_t key_len = 0;
    esp_fill_random(random, sizeof(random));
    mbedtls_base64_encode((unsigned char *)key, sizeof(key), &key_len, random, sizeof(random));
    if (!u->default_port) {
        snprintf(port, sizeof(port), ":%u", u->port);
    }
    int n = snprintf(head, cap,
                     "GET %.*s HTTP/1.1\r\nHost: %s%s\r\n"
                     "Upgrade: websocket\r\nConnection: Upgrade\r\n"
                     "Sec-WebSocket-Version: 13\r\nSec-WebSocket-Key: %s\r\n%s\r\n",
                     (int)u->path_len, u->path, u->host, port, key, headers != NULL ? headers : "");
    if (n < 0 || (size_t)n >= cap) {
        net_set_error("request headers too large");
        return false;
    }
    if (!net_conn_send(conn, head, (size_t)n, ws->timeout_ms)) {
        return false;
    }

    /* Read the reply up to its blank line and not a byte further: what
     * follows already belongs to the WebSocket. */
    size_t len = 0;
    while (len < 4 || memcmp(head + len - 4, "\r\n\r\n", 4) != 0) {
        if (len == cap) {
            net_set_error("response headers too large");
            return false;
        }
        int r = net_conn_recv(conn, head + len, 1, ws->timeout_ms);
        if (r == NET_CLOSED) {
            net_set_error("connection closed before a response arrived");
        }
        if (r <= 0) {
            return false;
        }
        len++;
    }
    if (len < 16 || memcmp(head, "HTTP/1.1 ", 9) != 0) {
        net_set_error("the reply is not HTTP");
        return false;
    }
    int status = atoi(head + 9);
    if (status != 101) {
        net_set_errorf("the server refused the WebSocket (status %d)", status);
        return false;
    }
    if (!ws_accept_key(key, expected) ||
        !http_find_header(head, len, "Sec-WebSocket-Accept", value, sizeof(value)) ||
        strcmp(value, expected) != 0) {
        net_set_error("the server's WebSocket handshake reply is wrong");
        return false;
    }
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
    net_conn_t *conn = net_conn_open(u.host, u.port, u.tls, timeout_ms);
    if (conn == NULL) {
        return NULL;
    }
    const ws_io_t io = { client_recv, client_send, client_close, conn };
    ws_t *ws = ws_attach(&io, true, timeout_ms);
    if (ws == NULL || !client_handshake(ws, conn, &u, headers)) {
        net_conn_close(conn);
        free(ws);
        return NULL;
    }
    return ws;
}

#endif /* !CONFIG_NET_WS_IMPL_ESPRESSIF */

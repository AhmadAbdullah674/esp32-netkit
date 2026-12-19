/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/*
 * net_http, net_ws, net_http_server and net_tls, without a network: the
 * clients talk to the server on this same board through 127.0.0.1.
 * TLS uses the test certificates from certs/ (tools/make_certs.py), built
 * into the firmware.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "net_conn.h"
#include "net_http.h"
#include "net_http_server.h"
#include "net_socket.h"
#include "net_time.h"
#include "net_tls.h"
#include "net_ws.h"
#include "osal.h"
#include "test_routes.h"
#include "unity.h"

#define HTTP_PORT   8080
#define HTTPS_PORT  8443
#define BASE        "http://127.0.0.1:8080"
#define TLS_BASE    "https://127.0.0.1:8443"

extern const char root_ca_pem[] asm("_binary_root_ca_pem_start");
extern const char board_pem[] asm("_binary_board_pem_start");
extern const char board_key[] asm("_binary_board_key_start");

static http_server_t *s_http, *s_https;

static void stop_servers(void)
{
    TEST_ASSERT_TRUE_MESSAGE(http_server_stop(s_http), "http server did not stop");
    TEST_ASSERT_TRUE_MESSAGE(http_server_stop(s_https), "https server did not stop");
    s_http = s_https = NULL;
}

static void need_http(void)
{
    TEST_ASSERT_TRUE(net_stack_init());
    if (s_http == NULL) {
        const http_server_config_t cfg = {
            .routes = test_routes, .route_count = test_route_count, .port = HTTP_PORT, .timeout_ms = 5000,
        };
        s_http = http_server_start(&cfg);
        TEST_ASSERT_NOT_NULL_MESSAGE(s_http, net_last_error());
    }
}

static void need_https(void)
{
    TEST_ASSERT_TRUE(net_stack_init());
    if (!net_time_is_set()) {
        net_time_set(KIT_BUILD_TIME);       /* no network here: the build time is close enough */
    }
    if (s_https == NULL) {
        TEST_ASSERT_EQUAL_MESSAGE(0, net_tls_open_count(), "TLS connections left open by an earlier test");
        TEST_ASSERT_TRUE_MESSAGE(net_tls_set_ca_pem(root_ca_pem), net_last_error());
        TEST_ASSERT_TRUE_MESSAGE(net_tls_set_server_cert_pem(board_pem, board_key), net_last_error());
        const http_server_config_t cfg = {
            .routes = test_routes, .route_count = test_route_count, .port = HTTPS_PORT, .tls = true,
            .timeout_ms = 5000,
        };
        s_https = http_server_start(&cfg);
        TEST_ASSERT_NOT_NULL_MESSAGE(s_https, net_last_error());
    }
}

/* ---- Pieces that need no connection ------------------------------------ */

TEST_CASE("http: URLs are taken apart", "[http]")
{
    http_url_t u;
    TEST_ASSERT_TRUE(http_parse_url("http://example.com", &u));
    TEST_ASSERT_FALSE(u.tls);
    TEST_ASSERT_EQUAL(80, u.port);
    TEST_ASSERT_TRUE(u.default_port);
    TEST_ASSERT_EQUAL_STRING("example.com", u.host);
    TEST_ASSERT_EQUAL_STRING_LEN("/", u.path, u.path_len);
    TEST_ASSERT_EQUAL(1, u.path_len);

    TEST_ASSERT_TRUE(http_parse_url("HTTPS://Host.test:8443/a/b?x=1&y=2#part", &u));
    TEST_ASSERT_TRUE(u.tls);
    TEST_ASSERT_EQUAL(8443, u.port);
    TEST_ASSERT_FALSE(u.default_port);
    TEST_ASSERT_EQUAL_STRING("Host.test", u.host);
    TEST_ASSERT_EQUAL(12, u.path_len);
    TEST_ASSERT_EQUAL_STRING_LEN("/a/b?x=1&y=2", u.path, u.path_len);

    TEST_ASSERT_TRUE(http_parse_url("ws://10.0.0.7/feed", &u));
    TEST_ASSERT_FALSE(u.tls);
    TEST_ASSERT_EQUAL(80, u.port);
    TEST_ASSERT_TRUE(http_parse_url("wss://example.com", &u));
    TEST_ASSERT_TRUE(u.tls);
    TEST_ASSERT_EQUAL(443, u.port);

    TEST_ASSERT_FALSE(http_parse_url("ftp://example.com/", &u));
    TEST_ASSERT_FALSE(http_parse_url("example.com/path", &u));
    TEST_ASSERT_FALSE(http_parse_url("http:///path", &u));
    TEST_ASSERT_FALSE(http_parse_url("http://example.com:0/", &u));
    TEST_ASSERT_FALSE(http_parse_url("http://example.com:70000/", &u));
    TEST_ASSERT_FALSE(http_parse_url("http://example.com:port/", &u));
    TEST_ASSERT_FALSE(http_parse_url("http://example.com?x=1", &u));
}

TEST_CASE("http: headers are found whatever their case and spacing", "[http]")
{
    static const char head[] = "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\ncontent-length:42\r\n"
                               "X-Padded:   spaced out  \r\nX-Empty:\r\n\r\n";
    char v[32];
    TEST_ASSERT_TRUE(http_find_header(head, sizeof(head) - 1, "content-type", v, sizeof(v)));
    TEST_ASSERT_EQUAL_STRING("text/plain", v);
    TEST_ASSERT_TRUE(http_find_header(head, sizeof(head) - 1, "Content-Length", v, sizeof(v)));
    TEST_ASSERT_EQUAL_STRING("42", v);
    TEST_ASSERT_TRUE(http_find_header(head, sizeof(head) - 1, "X-Padded", v, sizeof(v)));
    TEST_ASSERT_EQUAL_STRING("spaced out", v);
    TEST_ASSERT_TRUE(http_find_header(head, sizeof(head) - 1, "X-Empty", v, sizeof(v)));
    TEST_ASSERT_EQUAL_STRING("", v);
    TEST_ASSERT_FALSE(http_find_header(head, sizeof(head) - 1, "Content", v, sizeof(v)));
    TEST_ASSERT_FALSE(http_find_header(head, sizeof(head) - 1, "X-Missing", v, sizeof(v)));
    TEST_ASSERT_FALSE(http_find_header(head, sizeof(head) - 1, "HTTP/1.1 200 OK", v, sizeof(v)));
    TEST_ASSERT_FALSE_MESSAGE(http_find_header(head, sizeof(head) - 1, "Content-Type", v, 5),
                              "a value that does not fit must not be cut short");
}

TEST_CASE("ws: handshake answer for the key in the RFC", "[ws]")
{
    char accept[WS_ACCEPT_LEN];
    TEST_ASSERT_TRUE(ws_accept_key("dGhlIHNhbXBsZSBub25jZQ==", accept));
    TEST_ASSERT_EQUAL_STRING("s3pPLMBiTxaQ9kYGzzhZRbK+xOo=", accept);
    TEST_ASSERT_FALSE(ws_accept_key("too short", accept));
}

/* ---- HTTP -------------------------------------------------------------- */

TEST_CASE("http: GET and POST in one call", "[http]")
{
    need_http();
    char body[128];
    http_response_t resp;

    int n = http_get(BASE "/", body, sizeof(body), &resp);
    TEST_ASSERT_GREATER_OR_EQUAL_MESSAGE(0, n, net_last_error());
    TEST_ASSERT_EQUAL(200, resp.status);
    TEST_ASSERT_EQUAL(strlen(TEST_HELLO), resp.content_length);
    TEST_ASSERT_EQUAL_STRING(TEST_HELLO, body);

    n = http_get(BASE "/query?name=two%20words+more%21&x=1", body, sizeof(body), &resp);
    TEST_ASSERT_GREATER_OR_EQUAL_MESSAGE(0, n, net_last_error());
    TEST_ASSERT_EQUAL_STRING("two words more!", body);

    n = http_post(BASE "/echo", "text/plain", "ping", 4, body, sizeof(body), &resp);
    TEST_ASSERT_EQUAL_MESSAGE(4, n, net_last_error());
    TEST_ASSERT_EQUAL(200, resp.status);
    TEST_ASSERT_EQUAL_STRING("ping", body);

    n = http_post(BASE "/echo", NULL, NULL, 0, body, sizeof(body), &resp);
    TEST_ASSERT_EQUAL_MESSAGE(0, n, net_last_error());
    TEST_ASSERT_EQUAL(200, resp.status);
}

TEST_CASE("http: error statuses are answers, not failures", "[http]")
{
    need_http();
    char body[96];
    http_response_t resp;
    TEST_ASSERT_GREATER_THAN_MESSAGE(0, http_get(BASE "/missing", body, sizeof(body), &resp), net_last_error());
    TEST_ASSERT_EQUAL(404, resp.status);
    TEST_ASSERT_GREATER_THAN(0, http_post(BASE "/query", NULL, "x", 1, body, sizeof(body), &resp));
    TEST_ASSERT_EQUAL(405, resp.status);
    TEST_ASSERT_GREATER_THAN(0, http_get(BASE "/silent", body, sizeof(body), &resp));
    TEST_ASSERT_EQUAL(500, resp.status);
}

TEST_CASE("http: failures say why", "[http]")
{
    need_http();
    char body[8];
    TEST_ASSERT_EQUAL(HTTP_ERROR, http_get("http://127.0.0.1:8099/", body, sizeof(body), NULL));
    TEST_ASSERT_EQUAL_STRING("connection refused", net_last_error());
    TEST_ASSERT_EQUAL(HTTP_ERROR, http_get("gopher://127.0.0.1/", body, sizeof(body), NULL));
    TEST_ASSERT_EQUAL(HTTP_ERROR, http_get(BASE "/", body, sizeof(body), NULL));
    TEST_ASSERT_EQUAL_STRING("response body larger than the buffer", net_last_error());
}

TEST_CASE("http: one connection serves many requests", "[http]")
{
    need_http();
    char body[64], value[32];
    http_response_t resp;
    http_client_t *c = http_client_open(BASE, 5000);
    TEST_ASSERT_NOT_NULL_MESSAGE(c, net_last_error());

    for (int i = 0; i < 5; i++) {
        char path[32], want[8];
        snprintf(path, sizeof(path), "/query?name=n%d", i);
        snprintf(want, sizeof(want), "n%d", i);
        const http_request_t req = { .url = path };
        TEST_ASSERT_TRUE_MESSAGE(http_client_request(c, &req, &resp), net_last_error());
        TEST_ASSERT_EQUAL(200, resp.status);
        TEST_ASSERT_EQUAL(2, http_client_read_all(c, body, sizeof(body)));
        TEST_ASSERT_EQUAL_STRING(want, body);
        TEST_ASSERT_EQUAL_MESSAGE(1, http_server_connection_count(s_http), "the connection was not reused");
    }

    /* Request headers reach the handler; reply headers reach the caller. */
    const http_request_t req = { .url = "/token", .headers = "X-Token: secret-123\r\n" };
    TEST_ASSERT_TRUE_MESSAGE(http_client_request(c, &req, &resp), net_last_error());
    TEST_ASSERT_TRUE(http_client_header(c, "content-type", value, sizeof(value)));
    TEST_ASSERT_EQUAL_STRING("text/plain", value);
    TEST_ASSERT_GREATER_THAN(0, http_client_read_all(c, body, sizeof(body)));
    TEST_ASSERT_EQUAL_STRING("secret-123", body);

    /* HEAD: the headers of a GET, and no body. */
    const http_request_t head = { .method = "HEAD", .url = "/" };
    TEST_ASSERT_TRUE_MESSAGE(http_client_request(c, &head, &resp), net_last_error());
    TEST_ASSERT_EQUAL(200, resp.status);
    TEST_ASSERT_EQUAL(strlen(TEST_HELLO), resp.content_length);
    TEST_ASSERT_EQUAL(0, http_client_read_all(c, body, sizeof(body)));

    /* A reply left unread does not confuse the next request. */
    const http_request_t unread = { .url = "/stream?n=50" };
    TEST_ASSERT_TRUE(http_client_request(c, &unread, &resp));
    const http_request_t next = { .url = "/" };
    TEST_ASSERT_TRUE_MESSAGE(http_client_request(c, &next, &resp), net_last_error());
    TEST_ASSERT_GREATER_THAN(0, http_client_read_all(c, body, sizeof(body)));
    TEST_ASSERT_EQUAL_STRING(TEST_HELLO, body);
    http_client_close(c);
}

TEST_CASE("http: a reply of unknown length arrives whole", "[http]")
{
    need_http();
    char *body = malloc(2048), *want = malloc(2048);
    TEST_ASSERT_NOT_NULL(body);
    TEST_ASSERT_NOT_NULL(want);
    size_t len = 0;
    for (int i = 0; i < 150; i++) {
        len += (size_t)snprintf(want + len, 2048 - len, "line %d\n", i);
    }
    http_response_t resp;
    int n = http_get(BASE "/stream?n=150", body, 2048, &resp);
    bool same = n == (int)len && memcmp(body, want, len) == 0;
    long content_length = resp.content_length;
    free(body);
    free(want);
    TEST_ASSERT_GREATER_OR_EQUAL_MESSAGE(0, n, net_last_error());
    TEST_ASSERT_EQUAL_MESSAGE(-1, content_length, "the server should not have known the length");
    TEST_ASSERT_TRUE_MESSAGE(same, "the body differs");
}

/* Send text to a server on this board over a bare TCP connection and collect
 * what comes back, until the server closes the connection or wait_ms pass.
 * Returns the byte count; reply gets a final 0. */
static size_t raw_exchange(uint16_t port, const char *text, char *reply, size_t cap, uint32_t wait_ms,
                           bool *closed)
{
    net_sock_t sock = net_tcp_connect("127.0.0.1", port, 2000);
    TEST_ASSERT_NOT_EQUAL_MESSAGE(NET_SOCK_INVALID, sock, net_last_error());
    bool sent = text[0] == '\0' || net_tcp_send(sock, text, strlen(text), 2000);
    size_t len = 0;
    uint64_t until = osal_time_ms() + wait_ms;
    *closed = false;
    for (uint64_t now; sent && len < cap - 1 && (now = osal_time_ms()) < until;) {
        int n = net_tcp_recv(sock, reply + len, cap - 1 - len, (uint32_t)(until - now));
        if (n <= 0) {
            *closed = n == NET_CLOSED;
            break;
        }
        len += (size_t)n;
    }
    reply[len] = '\0';
    net_close(sock);
    TEST_ASSERT_TRUE_MESSAGE(sent, "could not send the request");
    return len;
}

TEST_CASE("server: HEAD of a reply of unknown length sends the headers and nothing else", "[http]")
{
    need_http();
    char reply[512];
    bool closed;
    /* Two requests on one connection. Whatever the first reply leaves behind
     * would be read as the start of the second. */
    size_t n = raw_exchange(HTTP_PORT,
                            "HEAD /stream?n=3 HTTP/1.1\r\nHost: board\r\n\r\n"
                            "GET / HTTP/1.1\r\nHost: board\r\nConnection: close\r\n\r\n",
                            reply, sizeof(reply), 3000, &closed);
    TEST_ASSERT_GREATER_THAN(0, n);
    TEST_ASSERT_TRUE_MESSAGE(closed, "the server did not close after 'Connection: close'");
    char *second = strstr(reply, "\r\n\r\n");
    TEST_ASSERT_NOT_NULL(second);
    second += 4;
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(reply, "Transfer-Encoding: chunked\r\n"), reply);
    TEST_ASSERT_LESS_THAN_MESSAGE(second - reply, strstr(reply, "Transfer-Encoding") - reply, reply);
    TEST_ASSERT_EQUAL_STRING_LEN_MESSAGE("HTTP/1.1 200", second, 12, "bytes follow the headers of a HEAD reply");
    size_t hello = strlen(TEST_HELLO);
    TEST_ASSERT_GREATER_THAN(hello, n);
    TEST_ASSERT_EQUAL_STRING(TEST_HELLO, reply + n - hello);

    /* The same through the client: no body, and the connection stays usable. */
    char body[64];
    http_response_t resp;
    http_client_t *c = http_client_open(BASE, 5000);
    TEST_ASSERT_NOT_NULL_MESSAGE(c, net_last_error());
    const http_request_t head = { .method = "HEAD", .url = "/stream?n=3" };
    TEST_ASSERT_TRUE_MESSAGE(http_client_request(c, &head, &resp), net_last_error());
    TEST_ASSERT_EQUAL(200, resp.status);
    TEST_ASSERT_EQUAL(-1, resp.content_length);
    TEST_ASSERT_EQUAL(0, http_client_read_all(c, body, sizeof(body)));
    const http_request_t next = { .url = "/" };
    TEST_ASSERT_TRUE_MESSAGE(http_client_request(c, &next, &resp), net_last_error());
    TEST_ASSERT_GREATER_THAN(0, http_client_read_all(c, body, sizeof(body)));
    TEST_ASSERT_EQUAL_STRING(TEST_HELLO, body);
    http_client_close(c);
}

TEST_CASE("server: half a request is answered with 408, silence with nothing", "[http]")
{
    TEST_ASSERT_TRUE(net_stack_init());
    /* A server of its own, so the wait is half a second and not five. */
    const http_server_config_t cfg = {
        .routes = test_routes, .route_count = test_route_count, .port = 8081, .timeout_ms = 500,
    };
    http_server_t *server = http_server_start(&cfg);
    TEST_ASSERT_NOT_NULL_MESSAGE(server, net_last_error());

    char half[160], silent[32];
    bool half_closed, silent_closed;
    uint64_t start = osal_time_ms();
    size_t half_len = raw_exchange(8081, "GET / HTTP/1.1\r\nHost: boa", half, sizeof(half), 3000, &half_closed);
    unsigned took = (unsigned)(osal_time_ms() - start);
    size_t silent_len = raw_exchange(8081, "", silent, sizeof(silent), 3000, &silent_closed);
    TEST_ASSERT_TRUE(http_server_stop(server));

    printf("408 after %u ms\n", took);
    TEST_ASSERT_GREATER_THAN(0, half_len);
    TEST_ASSERT_EQUAL_STRING_LEN_MESSAGE("HTTP/1.1 408 Request Timeout\r\n", half, 30, half);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(half, "Connection: close\r\n"), half);
    TEST_ASSERT_TRUE_MESSAGE(half_closed, "the connection stayed open after the 408");
    TEST_ASSERT_UINT_WITHIN(400, 600, took);
    TEST_ASSERT_EQUAL_MESSAGE(0, silent_len, "a connection that asked nothing got a reply");
    TEST_ASSERT_TRUE_MESSAGE(silent_closed, "an idle connection was not closed");
}

/* Send size pattern bytes to path in pieces; with echo, read them back and compare. */
static void upload_in_pieces(const char *base, const char *path, size_t size, bool echo)
{
    uint8_t buf[200];
    char text[48], want[48];
    unsigned sum = 0;
    http_response_t resp;
    http_client_t *c = http_client_open(base, 10000);
    TEST_ASSERT_NOT_NULL_MESSAGE(c, net_last_error());

    const http_request_t req = { .method = "POST", .url = path, .body_len = size };
    bool ok = http_client_begin(c, &req);
    for (size_t sent = 0; ok && sent < size;) {
        size_t n = size - sent < sizeof(buf) ? size - sent : sizeof(buf);
        for (size_t i = 0; i < n; i++) {
            buf[i] = test_pattern(sent + i);
            sum += buf[i];
        }
        ok = http_client_write(c, buf, n);
        sent += n;
    }
    ok = ok && http_client_finish(c, &resp);
    bool same = ok && resp.status == 200;
    if (same && echo) {
        size_t got = 0;
        int n;
        while ((n = http_client_read(c, buf, sizeof(buf))) > 0) {
            for (int i = 0; i < n; i++) {
                same = same && buf[i] == test_pattern(got + (size_t)i);
            }
            got += (size_t)n;
        }
        same = same && n == 0 && got == size;
    } else if (same) {
        snprintf(want, sizeof(want), "len=%u sum=%u", (unsigned)size, sum);
        same = http_client_read_all(c, text, sizeof(text)) > 0 && strcmp(text, want) == 0;
    }
    http_client_close(c);
    TEST_ASSERT_TRUE_MESSAGE(ok, net_last_error());
    TEST_ASSERT_TRUE_MESSAGE(same, "data lost or changed");
}

/* The echo is kept to 6 KB: the client here sends its whole body before it
 * reads, so the echo has to fit in the TCP buffers in between (2 x 5.7 KB). */
TEST_CASE("http: bodies in pieces, 40 KB up, 6 KB up and down", "[http]")
{
    need_http();
    uint64_t start = osal_time_ms();
    upload_in_pieces(BASE, "/sum", 40000, false);
    printf("40 KB up: %u ms\n", (unsigned)(osal_time_ms() - start));
    upload_in_pieces(BASE, "/echo", 6000, true);
}

/* ---- WebSocket --------------------------------------------------------- */

/* Take in echoed data that has arrived, comparing it with the pattern.
 * Returns false once the message is complete. */
static bool ws_take_echo(ws_t *ws, size_t *got, uint32_t timeout_ms, const char *note)
{
    uint8_t buf[256];
    ws_msg_t msg;
    for (;;) {
        int n = ws_recv(ws, buf, sizeof(buf), &msg, timeout_ms);
        if (n == WS_TIMEOUT && timeout_ms == 0) {
            return true;
        }
        TEST_ASSERT_GREATER_OR_EQUAL_MESSAGE(0, n, note);
        TEST_ASSERT_EQUAL_MESSAGE(WS_BINARY, msg.type, note);
        for (int i = 0; i < n; i++) {
            if (buf[i] != test_pattern(*got + (size_t)i)) {
                TEST_FAIL_MESSAGE(note);
            }
        }
        *got += (size_t)n;
        if (msg.final) {
            return false;
        }
    }
}

/* Send size pattern bytes as one binary message and compare the echo.
 * The echo starts to come back while the message is still being sent, so
 * it is read in between: otherwise both sides would wait for the other to
 * make room. */
static void ws_echo_binary(ws_t *ws, size_t size)
{
    uint8_t buf[256];
    char note[48];
    size_t got = 0;
    bool more = true;
    snprintf(note, sizeof(note), "binary message of %u bytes", (unsigned)size);

    TEST_ASSERT_TRUE_MESSAGE(ws_send_begin(ws, WS_BINARY, size), net_last_error());
    for (size_t sent = 0; sent < size;) {
        size_t n = size - sent < sizeof(buf) ? size - sent : sizeof(buf);
        for (size_t i = 0; i < n; i++) {
            buf[i] = test_pattern(sent + i);
        }
        TEST_ASSERT_TRUE_MESSAGE(ws_send_part(ws, buf, n), net_last_error());
        sent += n;
        more = more && ws_take_echo(ws, &got, 0, note);
    }
    if (more) {
        ws_take_echo(ws, &got, 5000, note);
    }
    TEST_ASSERT_EQUAL_MESSAGE(size, got, note);
}

static void ws_checks(const char *url)
{
    char buf[64];
    ws_msg_t msg;
    ws_t *ws = ws_connect(url, NULL, 5000);
    TEST_ASSERT_NOT_NULL_MESSAGE(ws, net_last_error());

    /* Text. */
    TEST_ASSERT_TRUE(ws_send_text(ws, "hello over a websocket"));
    int n = ws_recv(ws, buf, sizeof(buf), &msg, 5000);
    TEST_ASSERT_EQUAL_MESSAGE(22, n, net_last_error());
    TEST_ASSERT_EQUAL(WS_TEXT, msg.type);
    TEST_ASSERT_TRUE(msg.final);
    TEST_ASSERT_EQUAL_STRING_LEN("hello over a websocket", buf, 22);

    /* Binary, at every size where the frame layout changes. */
    static const size_t sizes[] = { 0, 1, 125, 126, 127, 1000, 65535, 65536, 70000 };
    uint64_t start = osal_time_ms();
    for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
        ws_echo_binary(ws, sizes[i]);
    }
    printf("%s: 9 binary messages (203 KB) there and back in %u ms\n", url, (unsigned)(osal_time_ms() - start));

    /* A message sent as fragments comes back as one message. */
    TEST_ASSERT_TRUE(ws_send_fragment(ws, WS_TEXT, "one ", 4, false));
    TEST_ASSERT_TRUE(ws_send_fragment(ws, WS_TEXT, "two ", 4, false));
    TEST_ASSERT_TRUE(ws_send_fragment(ws, WS_TEXT, "three", 5, true));
    size_t got = 0;
    msg.final = false;
    while (!msg.final) {
        n = ws_recv(ws, buf + got, sizeof(buf) - got, &msg, 5000);
        TEST_ASSERT_GREATER_OR_EQUAL_MESSAGE(0, n, net_last_error());
        got += (size_t)n;
    }
    TEST_ASSERT_EQUAL(WS_TEXT, msg.type);
    TEST_ASSERT_EQUAL(13, got);
    TEST_ASSERT_EQUAL_STRING_LEN("one two three", buf, 13);

    /* Nothing waiting: a timeout, and the connection stays usable. */
    TEST_ASSERT_EQUAL(WS_TIMEOUT, ws_recv(ws, buf, sizeof(buf), &msg, 0));
    TEST_ASSERT_EQUAL(WS_TIMEOUT, ws_recv(ws, buf, sizeof(buf), &msg, 100));

    /* Ping: the pong is taken in while waiting for the next message. */
    TEST_ASSERT_EQUAL(0, ws_pong_count(ws));
    TEST_ASSERT_TRUE(ws_ping(ws));
    TEST_ASSERT_TRUE(ws_send_text(ws, "after the ping"));
    TEST_ASSERT_EQUAL(14, ws_recv(ws, buf, sizeof(buf), &msg, 5000));
    TEST_ASSERT_EQUAL(1, ws_pong_count(ws));
    TEST_ASSERT_EQUAL(0, ws_close_code(ws));
    ws_close(ws);
}

/* A transport for ws_attach() whose data has arrived only as far as the
 * test says. */
typedef struct {
    const uint8_t *data;
    size_t arrived;
    size_t taken;
    uint32_t longest_wait;      /* the longest time it was asked to wait */
    uint8_t sent[64];
    size_t sent_len;
} script_t;

static int script_recv(void *ctx, void *buf, size_t cap, uint32_t timeout_ms)
{
    script_t *s = ctx;
    size_t n = s->arrived - s->taken;
    s->longest_wait = timeout_ms > s->longest_wait ? timeout_ms : s->longest_wait;
    if (n == 0) {
        net_set_error("timed out");
        return NET_TIMEOUT;
    }
    n = n < cap ? n : cap;
    memcpy(buf, s->data + s->taken, n);
    s->taken += n;
    return (int)n;
}

static bool script_send(void *ctx, const void *data, size_t len, uint32_t timeout_ms)
{
    script_t *s = ctx;
    (void)timeout_ms;
    if (len > sizeof(s->sent) - s->sent_len) {
        return false;
    }
    memcpy(s->sent + s->sent_len, data, len);
    s->sent_len += len;
    return true;
}

TEST_CASE("ws: frames that arrive byte by byte do not make ws_recv() wait", "[ws]")
{
    enum { HEAD = 16, SIZE = 300, END = 4 };
    /* From a server: the text "hello", a ping "abc", 300 bytes, and a goodbye. */
    static uint8_t from_server[HEAD + SIZE + END] = {
        0x81, 5, 'h', 'e', 'l', 'l', 'o', 0x89, 3, 'a', 'b', 'c', 0x82, 126, SIZE >> 8, SIZE & 0xFF,
    };
    static const uint8_t goodbye[END] = { 0x88, 2, 1000 >> 8, 1000 & 0xFF };
    for (size_t i = 0; i < SIZE; i++) {
        from_server[HEAD + i] = test_pattern(i);
    }
    memcpy(from_server + HEAD + SIZE, goodbye, END);

    script_t s = { .data = from_server };
    const ws_io_t io = { script_recv, script_send, NULL, &s };
    ws_t *ws = ws_attach(&io, true, 5000);
    TEST_ASSERT_NOT_NULL(ws);
    uint8_t buf[32];
    char text[8] = "";
    size_t text_len = 0, bytes = 0;
    ws_msg_t msg;
    int n;
    for (s.arrived = 1; s.arrived <= sizeof(from_server); s.arrived++) {
        while ((n = ws_recv(ws, buf, sizeof(buf), &msg, 0)) > 0) {
            for (int i = 0; i < n; i++) {
                if (msg.type == WS_TEXT && text_len < sizeof(text) - 1) {
                    text[text_len++] = (char)buf[i];
                } else {
                    TEST_ASSERT_EQUAL_HEX8(test_pattern(bytes), buf[i]);
                    bytes++;
                }
            }
        }
        TEST_ASSERT_EQUAL(s.arrived < sizeof(from_server) ? WS_TIMEOUT : WS_CLOSED, n);
    }
    TEST_ASSERT_EQUAL_STRING("hello", text);
    TEST_ASSERT_EQUAL(SIZE, bytes);
    TEST_ASSERT_EQUAL(1000, ws_close_code(ws));
    TEST_ASSERT_EQUAL_MESSAGE(0, s.longest_wait, "it waited for the rest of a frame");
    /* Both were answered, with a mask: the ping and the goodbye. */
    TEST_ASSERT_EQUAL((2 + 4 + 3) + (2 + 4 + 2), s.sent_len);
    TEST_ASSERT_EQUAL_HEX8(0x8A, s.sent[0]);
    TEST_ASSERT_EQUAL_HEX8(0x88, s.sent[9]);
    ws_close(ws);

    /* From a client: the longest header there is, 14 bytes. */
    static const uint8_t from_client[] = {
        0x82, 0x80 | 127, 0, 0, 0, 0, 0, 0, 0, 3, 1, 2, 3, 4, 'a' ^ 1, 'b' ^ 2, 'c' ^ 3,
    };
    s = (script_t){ .data = from_client };
    ws = ws_attach(&io, false, 5000);
    TEST_ASSERT_NOT_NULL(ws);
    for (s.arrived = 1; s.arrived <= sizeof(from_client); s.arrived++) {
        n = ws_recv(ws, buf, sizeof(buf), &msg, 0);
        if (s.arrived <= 14) {
            TEST_ASSERT_EQUAL(WS_TIMEOUT, n);
        } else {
            TEST_ASSERT_EQUAL(1, n);
            TEST_ASSERT_EQUAL_HEX8('a' + (s.arrived - 15), buf[0]);
            TEST_ASSERT_EQUAL(s.arrived == sizeof(from_client), msg.final);
        }
    }
    ws_close(ws);
}

TEST_CASE("ws: text, binary up to 70 KB, fragments, ping", "[ws]")
{
    need_http();
    ws_checks("ws://127.0.0.1:8080/ws");
}

TEST_CASE("ws: refused where there is no WebSocket", "[ws]")
{
    need_http();
    TEST_ASSERT_NULL(ws_connect(BASE "/", NULL, 5000));
    TEST_ASSERT_EQUAL_STRING("the server refused the WebSocket (status 200)", net_last_error());
    TEST_ASSERT_NULL(ws_connect("ws://127.0.0.1:8080/missing", NULL, 5000));
    TEST_ASSERT_EQUAL_STRING("the server refused the WebSocket (status 404)", net_last_error());
    TEST_ASSERT_NULL(ws_connect("ws://127.0.0.1:8099/ws", NULL, 5000));
    TEST_ASSERT_EQUAL_STRING("connection refused", net_last_error());
}

TEST_CASE("server: more clients than connections wait their turn", "[http]")
{
    need_http();
    /* The server allows 4 connections. Hold 4 WebSockets open, then ask for a page. */
    ws_t *ws[4];
    for (int i = 0; i < 4; i++) {
        ws[i] = ws_connect("ws://127.0.0.1:8080/ws", NULL, 5000);
        TEST_ASSERT_NOT_NULL_MESSAGE(ws[i], net_last_error());
    }
    TEST_ASSERT_EQUAL(4, http_server_connection_count(s_http));
    http_client_t *c = http_client_open(BASE, 1500);
    TEST_ASSERT_NOT_NULL_MESSAGE(c, net_last_error());
    const http_request_t req = { .url = "/" };
    http_response_t resp;
    TEST_ASSERT_FALSE_MESSAGE(http_client_request(c, &req, &resp), "served although the server was full");

    ws_close(ws[0]);
    char body[64];
    TEST_ASSERT_TRUE_MESSAGE(http_client_request(c, &req, &resp), net_last_error());
    TEST_ASSERT_GREATER_THAN(0, http_client_read_all(c, body, sizeof(body)));
    TEST_ASSERT_EQUAL_STRING(TEST_HELLO, body);
    http_client_close(c);
    for (int i = 1; i < 4; i++) {
        ws_close(ws[i]);
    }
}

/* ---- TLS --------------------------------------------------------------- */

/* Lowest free heap seen while s_watch_heap is set, sampled every 5 ms. */
static volatile bool s_watch_heap;
static volatile bool s_watch_ended;
static volatile size_t s_heap_low;

static void heap_watch_task(void *arg)
{
    while (s_watch_heap) {
        size_t now = heap_caps_get_free_size(MALLOC_CAP_8BIT);
        if (now < s_heap_low) {
            s_heap_low = now;
        }
        osal_sleep_ms(5);
    }
    s_watch_ended = true;
}

TEST_CASE("tls: https and wss, with heap and time of a handshake", "[tls]")
{
    need_https();
    char body[64];
    http_response_t resp;

    /* Warm up: the first connection also loads the certificates. */
    TEST_ASSERT_GREATER_THAN_MESSAGE(0, http_get(TLS_BASE "/", body, sizeof(body), &resp), net_last_error());
    TEST_ASSERT_EQUAL_STRING(TEST_HELLO, body);
    osal_sleep_ms(300);

    s_watch_heap = true;
    s_watch_ended = false;
    TEST_ASSERT_NOT_NULL(osal_task_create("heap_watch", heap_watch_task, NULL, 2048, 10, OSAL_CORE_ANY));
    osal_sleep_ms(50);
    size_t before = heap_caps_get_free_size(MALLOC_CAP_8BIT);
    s_heap_low = before;
    uint64_t start = osal_time_ms();
    http_client_t *c = http_client_open(TLS_BASE, 10000);
    unsigned handshake_ms = (unsigned)(osal_time_ms() - start);
    size_t open = heap_caps_get_free_size(MALLOC_CAP_8BIT);
    size_t lowest = s_heap_low;
    s_watch_heap = false;
    while (!s_watch_ended) {
        osal_sleep_ms(5);
    }
    TEST_ASSERT_NOT_NULL_MESSAGE(c, net_last_error());
    TEST_ASSERT_EQUAL(2, net_tls_open_count());     /* the client's end and the server's end */
    printf("TLS on loopback, client and server both on this board:\n"
           "  handshake %u ms; heap %u free before, %u at the lowest point, %u with the connection open\n"
           "  (both ends together: %u bytes while open, %u more during the handshake)\n",
           handshake_ms, (unsigned)before, (unsigned)lowest, (unsigned)open,
           (unsigned)(before - open), (unsigned)(open - lowest));

    const http_request_t req = { .url = "/query?name=over+tls" };
    TEST_ASSERT_TRUE_MESSAGE(http_client_request(c, &req, &resp), net_last_error());
    TEST_ASSERT_GREATER_THAN(0, http_client_read_all(c, body, sizeof(body)));
    TEST_ASSERT_EQUAL_STRING("over tls", body);
    http_client_close(c);

    upload_in_pieces(TLS_BASE, "/sum", 20000, false);
    upload_in_pieces(TLS_BASE, "/echo", 3000, true);
    ws_checks("wss://127.0.0.1:8443/ws");
}

/* What tasks need that share a connection. */
TEST_CASE("tls: waiting and sending apart from each other, also without TLS", "[http][tls]")
{
    static const char request[] = "GET / HTTP/1.1\r\nHost: board\r\nConnection: close\r\n\r\n";
    char buf[64];
    need_http();
    need_https();
    for (int tls = 0; tls < 2; tls++) {
        net_conn_t *c = net_conn_open("127.0.0.1", tls ? HTTPS_PORT : HTTP_PORT, tls, 5000);
        TEST_ASSERT_NOT_NULL_MESSAGE(c, net_last_error());
        uint64_t start = osal_time_ms();
        TEST_ASSERT_EQUAL_MESSAGE(0, net_conn_wait(c, NET_READABLE, 100), "nothing was sent yet");
        TEST_ASSERT_GREATER_THAN(80, (uint32_t)(osal_time_ms() - start));
        TEST_ASSERT_EQUAL(NET_WRITABLE, net_conn_wait(c, NET_READABLE | NET_WRITABLE, 1000));

        TEST_ASSERT_EQUAL_MESSAGE(strlen(request), net_conn_send_some(c, request, strlen(request)), net_last_error());
        TEST_ASSERT_EQUAL(NET_READABLE, net_conn_wait(c, NET_READABLE, 5000));
        int n, total = 0;
        while ((n = net_conn_recv(c, buf, sizeof(buf), 5000)) > 0) {
            total += n;
        }
        TEST_ASSERT_EQUAL(NET_CLOSED, n);
        TEST_ASSERT_GREATER_THAN(20, total);
        /* With TLS the goodbye comes first and the end of the TCP connection a little later. */
        TEST_ASSERT_EQUAL_MESSAGE(NET_READABLE, net_conn_wait(c, NET_READABLE, 1000),
                                  "the end of the connection must be noticed too");
        net_conn_close(c);
    }
    TEST_ASSERT_EQUAL(-1, net_conn_wait(NULL, NET_READABLE, 0));
    TEST_ASSERT_EQUAL(NET_ERROR, net_conn_send_some(NULL, request, 1));
}

TEST_CASE("tls: refuses to connect when the checks cannot be made", "[tls]")
{
    need_https();
    char body[64];

    /* Without the date, a certificate's validity cannot be checked. */
    int64_t now = net_time_now();
    net_time_set(0);
    int n = http_get(TLS_BASE "/", body, sizeof(body), NULL);
    net_time_set(now);
    TEST_ASSERT_EQUAL(HTTP_ERROR, n);
    TEST_ASSERT_NOT_NULL(strstr(net_last_error(), "clock is not set"));

    /* The certificate is good until 10 years after it was made. */
    net_time_set(now + 11LL * 365 * 24 * 3600);
    n = http_get(TLS_BASE "/", body, sizeof(body), NULL);
    net_time_set(now);
    TEST_ASSERT_EQUAL(HTTP_ERROR, n);
    TEST_ASSERT_EQUAL_STRING("certificate expired", net_last_error());

    /* A root that did not sign the server's certificate (here: the server's own). */
    stop_servers();
    osal_sleep_ms(200);
    TEST_ASSERT_TRUE_MESSAGE(net_tls_set_ca_pem(board_pem), net_last_error());
    need_http();
    const http_server_config_t cfg = {
        .routes = test_routes, .route_count = test_route_count, .port = HTTPS_PORT, .tls = true,
    };
    http_server_t *server = http_server_start(&cfg);
    TEST_ASSERT_NOT_NULL(server);
    n = http_get(TLS_BASE "/", body, sizeof(body), NULL);
    const char *why = net_last_error();
    bool stopped = http_server_stop(server);
    osal_sleep_ms(200);
    TEST_ASSERT_TRUE(net_tls_set_ca_pem(root_ca_pem));
    TEST_ASSERT_TRUE(stopped);
    TEST_ASSERT_EQUAL(HTTP_ERROR, n);
    TEST_ASSERT_EQUAL_STRING("unknown certificate issuer", why);

    /* Plain HTTP on a TLS port, and TLS on a plain port. */
    need_https();
    TEST_ASSERT_EQUAL(HTTP_ERROR, http_get("https://127.0.0.1:8080/", body, sizeof(body), NULL));
    printf("https:// to a plain port: %s\n", net_last_error());
    TEST_ASSERT_EQUAL(HTTP_ERROR, http_get("http://127.0.0.1:8443/", body, sizeof(body), NULL));
    printf("http:// to a TLS port: %s\n", net_last_error());
    TEST_ASSERT_GREATER_THAN_MESSAGE(0, http_get(TLS_BASE "/", body, sizeof(body), NULL), net_last_error());
}

TEST_CASE("http: a full URL in a request may name another server", "[http][tls]")
{
    need_http();
    need_https();
    /* A third server, on the port a URL means when it gives none. */
    const http_server_config_t cfg = { .routes = test_routes, .route_count = test_route_count };
    http_server_t *web = http_server_start(&cfg);
    TEST_ASSERT_NOT_NULL_MESSAGE(web, net_last_error());

    static const struct {
        const char *url, *host;     /* the request, and the Host header the server must see */
    } steps[] = {
        { "/host",                        "127.0.0.1" },        /* a path: the server the client was opened for */
        { BASE "/host",                   "127.0.0.1:8080" },   /* another port */
        { "/host",                        "127.0.0.1:8080" },   /* a path now means that server */
        { TLS_BASE "/host",               "127.0.0.1:8443" },   /* another scheme: TLS */
        { "/host",                        "127.0.0.1:8443" },
        { "http://127.0.0.1/host",        "127.0.0.1" },        /* and back */
    };
    char body[64];
    http_response_t resp;
    http_client_t *c = http_client_open("http://127.0.0.1", 5000);
    bool ok = c != NULL;
    const char *why = ok ? "" : net_last_error();
    for (size_t i = 0; ok && i < sizeof(steps) / sizeof(steps[0]); i++) {
        const http_request_t req = { .url = steps[i].url };
        ok = http_client_request(c, &req, &resp) && http_client_read_all(c, body, sizeof(body)) >= 0;
        if (!ok) {
            why = net_last_error();
        } else if (strcmp(body, steps[i].host) != 0) {
            printf("step %u: Host was \"%s\", expected \"%s\"\n", (unsigned)i, body, steps[i].host);
            why = "the request went out with the wrong Host header";
            ok = false;
        } else if (i == 2 || i == 4) {
            /* Only the server last named has a connection, and it is the one from the step before. */
            osal_sleep_ms(300);
            int open = http_server_connection_count(web) + http_server_connection_count(s_http) +
                       http_server_connection_count(s_https);
            if (open != 1 || http_server_connection_count(i == 2 ? s_http : s_https) != 1) {
                why = "connections to the servers left behind are still open, or a new one was made";
                ok = false;
            }
        }
    }
    http_client_close(c);
    bool stopped = http_server_stop(web);
    TEST_ASSERT_TRUE_MESSAGE(ok, why);
    TEST_ASSERT_TRUE(stopped);
}

/* ---- Housekeeping ------------------------------------------------------ */

TEST_CASE("server: stops with a WebSocket open, and no memory is lost", "[http]")
{
    char body[64];
    need_http();
    need_https();
    /* Everything that is set up once has been set up by now. */
    http_get(BASE "/", body, sizeof(body), NULL);
    http_get(TLS_BASE "/", body, sizeof(body), NULL);
    printf("smallest free stack: http connection tasks %u bytes, https %u bytes\n",
           (unsigned)http_server_stack_free(s_http), (unsigned)http_server_stack_free(s_https));
    stop_servers();
    osal_sleep_ms(3500);        /* closed TCP connections are remembered for 2 s (see sdkconfig.defaults) */
    size_t before = heap_caps_get_free_size(MALLOC_CAP_8BIT);

    need_http();
    need_https();
    for (int i = 0; i < 5; i++) {
        TEST_ASSERT_GREATER_THAN_MESSAGE(0, http_get(BASE "/", body, sizeof(body), NULL), net_last_error());
        TEST_ASSERT_GREATER_THAN_MESSAGE(0, http_get(TLS_BASE "/", body, sizeof(body), NULL), net_last_error());
        ws_t *ws = ws_connect("wss://127.0.0.1:8443/ws", NULL, 5000);
        TEST_ASSERT_NOT_NULL_MESSAGE(ws, net_last_error());
        TEST_ASSERT_TRUE(ws_send_binary(ws, body, sizeof(body)));
        ws_close(ws);
    }
    /* Left open on purpose: the server must end its handler and close it. */
    ws_t *open = ws_connect("ws://127.0.0.1:8080/ws", NULL, 5000);
    TEST_ASSERT_NOT_NULL_MESSAGE(open, net_last_error());
    uint64_t start = osal_time_ms();
    stop_servers();
    printf("servers stopped in %u ms\n", (unsigned)(osal_time_ms() - start));
    ws_msg_t msg;
    TEST_ASSERT_EQUAL(WS_CLOSED, ws_recv(open, body, sizeof(body), &msg, 2000));
    TEST_ASSERT_EQUAL(1000, ws_close_code(open));
    ws_close(open);
    TEST_ASSERT_EQUAL(0, net_tls_open_count());

    osal_sleep_ms(3500);
    size_t after = heap_caps_get_free_size(MALLOC_CAP_8BIT);
    printf("heap before %u, after %u\n", (unsigned)before, (unsigned)after);
    TEST_ASSERT_INT_WITHIN_MESSAGE(64, (int)before, (int)after, "memory was not given back");
}

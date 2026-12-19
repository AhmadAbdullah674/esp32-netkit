/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/* net_http2 against the HTTP/2 test server on the computer
 * (tools/h2_server.py), and against the HTTP/1.1 one (tools/test_server.py)
 * to see that a server without HTTP/2 is refused. Wi-Fi is already connected. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "live.h"
#include "net_http2.h"
#include "net_socket.h"
#include "net_tls.h"
#include "osal.h"
#include "unity.h"

/* Something large to upload that takes no RAM: the app's own constant data,
 * which the chip reads straight from flash (the start and end of it are
 * symbols of ESP-IDF's linker script). */
extern const uint8_t _rodata_start[], _rodata_end[];
enum { UP_SIZE = 80000 };

static http2_client_t *open_client(const char *scheme, int port, uint32_t timeout_ms)
{
    char url[96];
    live_url(url, sizeof(url), scheme, port, "");
    http2_client_t *c = http2_client_open(url, timeout_ms);
    TEST_ASSERT_NOT_NULL_MESSAGE(c, net_last_error());
    return c;
}

/* GET path on an open client, the whole body into body. Returns its length. */
static int get(http2_client_t *c, const char *path, char *body, size_t cap, http_response_t *resp)
{
    const http_request_t req = { .url = path };
    TEST_ASSERT_TRUE_MESSAGE(http2_client_request(c, &req, resp), net_last_error());
    int n = http2_client_read_all(c, body, cap);
    TEST_ASSERT_GREATER_OR_EQUAL_MESSAGE(0, n, net_last_error());
    return n;
}

/* ---- One call ---------------------------------------------------------- */

static void get_and_post(const char *scheme, int port)
{
    char url[96], body[128];
    http_response_t resp;

    live_url(url, sizeof(url), scheme, port, "/hello");
    int n = http2_get(url, body, sizeof(body), &resp);
    TEST_ASSERT_GREATER_OR_EQUAL_MESSAGE(0, n, net_last_error());
    TEST_ASSERT_EQUAL(200, resp.status);
    TEST_ASSERT_EQUAL(34, resp.content_length);
    TEST_ASSERT_EQUAL_STRING("hello from the HTTP/2 test server\n", body);

    live_url(url, sizeof(url), scheme, port, "/echo");
    n = http2_post(url, "text/plain", "from the board", 14, body, sizeof(body), &resp);
    TEST_ASSERT_EQUAL_MESSAGE(14, n, net_last_error());
    TEST_ASSERT_EQUAL_STRING("from the board", body);

    /* A body that fills the buffer to the last byte (one is kept for the
     * final 0); one byte more is an error, not a cut text. */
    live_url(url, sizeof(url), scheme, port, "/big?size=127");
    TEST_ASSERT_EQUAL_MESSAGE(127, http2_get(url, body, sizeof(body), &resp), net_last_error());
    TEST_ASSERT_EQUAL(live_pattern(126), (uint8_t)body[126]);
    live_url(url, sizeof(url), scheme, port, "/big?size=128");
    TEST_ASSERT_EQUAL(HTTP2_ERROR, http2_get(url, body, sizeof(body), &resp));
    TEST_ASSERT_EQUAL_STRING("response body larger than the buffer", net_last_error());
}

TEST_CASE("live: http/2 GET and POST without TLS", "[live]")
{
    get_and_post("http", LIVE_H2_PLAIN);
}

TEST_CASE("live: http/2 GET and POST over TLS", "[live]")
{
    live_need_tls();
    get_and_post("https", LIVE_H2);
    TEST_ASSERT_EQUAL(0, net_tls_open_count());
}

/* ---- Client object ----------------------------------------------------- */

TEST_CASE("live: http/2 several requests on one connection, headers, statuses", "[live]")
{
    static char body[2048];
    char value[48], want[112];
    http_response_t resp;
    http2_client_t *c = open_client("http", LIVE_H2_PLAIN, 5000);

    /* /count tells how many requests the connection has served. */
    for (int i = 1; i <= 3; i++) {
        TEST_ASSERT_EQUAL(1, get(c, "/count", body, sizeof(body), &resp));
        TEST_ASSERT_EQUAL('0' + i, body[0]);
    }

    /* Headers of the reply; names are not case-sensitive. */
    get(c, "/hello", body, sizeof(body), &resp);
    TEST_ASSERT_TRUE(http2_client_header(c, "X-Test", value, sizeof(value)));
    TEST_ASSERT_EQUAL_STRING("yes", value);
    TEST_ASSERT_TRUE(http2_client_header(c, "content-type", value, sizeof(value)));
    TEST_ASSERT_EQUAL_STRING("text/plain", value);
    TEST_ASSERT_FALSE(http2_client_header(c, "x-absent", value, sizeof(value)));
    TEST_ASSERT_FALSE(http2_client_header(c, "content-type", value, 4));    /* does not fit */

    /* What the server saw of our request. "Connection" is not allowed in
     * HTTP/2 and must have been left out. */
    const http_request_t headers = { .url = "/headers?x=1", .headers = "X-Token: abc123\r\nConnection: close\r\n" };
    TEST_ASSERT_TRUE_MESSAGE(http2_client_request(c, &headers, &resp), net_last_error());
    TEST_ASSERT_GREATER_THAN(0, http2_client_read_all(c, body, sizeof(body)));
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(body, "x-token=abc123\n"), body);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(body, ":method=GET\n"), body);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(body, ":path=/headers?x=1\n"), body);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(body, ":scheme=http\n"), body);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(body, "user-agent=esp32-netkit\n"), body);
    TEST_ASSERT_NULL_MESSAGE(strstr(body, "connection="), body);
    live_url(want, sizeof(want), ":authority=", LIVE_H2_PLAIN, "\n");   /* ":authority=://a.b.c.d:7787\n" */
    memmove(want + 11, want + 14, strlen(want + 14) + 1);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(body, want), body);

    /* Statuses are answers, not failures. */
    TEST_ASSERT_EQUAL(10, get(c, "/status?code=404", body, sizeof(body), &resp));
    TEST_ASSERT_EQUAL(404, resp.status);
    TEST_ASSERT_EQUAL_STRING("status 404", body);
    TEST_ASSERT_EQUAL(0, get(c, "/status?code=204", body, sizeof(body), &resp));
    TEST_ASSERT_EQUAL(204, resp.status);

    /* HEAD: the headers of a GET, and no body. */
    const http_request_t head = { .method = "HEAD", .url = "/hello" };
    TEST_ASSERT_TRUE_MESSAGE(http2_client_request(c, &head, &resp), net_last_error());
    TEST_ASSERT_EQUAL(200, resp.status);
    TEST_ASSERT_EQUAL(34, resp.content_length);
    TEST_ASSERT_EQUAL(0, http2_client_read(c, body, sizeof(body)));

    /* An interim reply (status 103) is passed over; its headers are not kept. */
    get(c, "/info-first", body, sizeof(body), &resp);
    TEST_ASSERT_EQUAL(200, resp.status);
    TEST_ASSERT_EQUAL_STRING("after the interim reply\n", body);
    TEST_ASSERT_FALSE(http2_client_header(c, "link", value, sizeof(value)));

    /* More headers than the client keeps: the first ones are there, the
     * rest is dropped, and nothing else suffers. */
    get(c, "/many-headers?n=150", body, sizeof(body), &resp);
    TEST_ASSERT_EQUAL(200, resp.status);
    TEST_ASSERT_EQUAL_STRING("150 headers\n", body);
    TEST_ASSERT_TRUE(http2_client_header(c, "x-h-0", value, sizeof(value)));
    TEST_ASSERT_EQUAL_STRING("value-0", value);
    TEST_ASSERT_FALSE(http2_client_header(c, "x-h-149", value, sizeof(value)));

    /* All of this was one connection: 3 counts and 7 others so far. */
    get(c, "/count", body, sizeof(body), &resp);
    TEST_ASSERT_EQUAL_STRING("11", body);
    http2_client_close(c);
}

TEST_CASE("live: http/2 trailers arrive after the body", "[live]")
{
    char body[64], value[16];
    http_response_t resp;
    http2_client_t *c = open_client("http", LIVE_H2_PLAIN, 5000);
    const http_request_t req = { .url = "/trailers" };
    TEST_ASSERT_TRUE_MESSAGE(http2_client_request(c, &req, &resp), net_last_error());
    TEST_ASSERT_FALSE(http2_client_trailer(c, "x-trailer", value, sizeof(value)));
    TEST_ASSERT_EQUAL(30, http2_client_read_all(c, body, sizeof(body)));
    TEST_ASSERT_EQUAL_STRING("the body, before the trailers\n", body);
    TEST_ASSERT_TRUE(http2_client_trailer(c, "X-Trailer", value, sizeof(value)));
    TEST_ASSERT_EQUAL_STRING("yes", value);
    TEST_ASSERT_TRUE(http2_client_trailer(c, "x-length", value, sizeof(value)));
    TEST_ASSERT_EQUAL_STRING("30", value);
    TEST_ASSERT_FALSE(http2_client_header(c, "x-trailer", value, sizeof(value)));
    /* The next reply has none: the old ones are gone. */
    TEST_ASSERT_EQUAL(1, get(c, "/count", body, sizeof(body), &resp));
    TEST_ASSERT_FALSE(http2_client_trailer(c, "x-trailer", value, sizeof(value)));
    http2_client_close(c);
}

TEST_CASE("live: http/2 a reply left unread does not disturb the next request", "[live]")
{
    char body[64];
    uint8_t part[100];
    http_response_t resp;
    http2_client_t *c = open_client("http", LIVE_H2_PLAIN, 5000);
    for (int round = 0; round < 3; round++) {
        const http_request_t big = { .url = "/big?size=150000" };
        TEST_ASSERT_TRUE_MESSAGE(http2_client_request(c, &big, &resp), net_last_error());
        TEST_ASSERT_EQUAL(150000, resp.content_length);
        /* A read gives what has arrived, which may be less than asked for. */
        size_t got = 0;
        int n;
        while (got < sizeof(part) && (n = http2_client_read(c, part + got, sizeof(part) - got)) > 0) {
            got += (size_t)n;
        }
        TEST_ASSERT_EQUAL_MESSAGE(sizeof(part), got, net_last_error());
        TEST_ASSERT_EQUAL(live_pattern(99), part[99]);
        get(c, "/hello", body, sizeof(body), &resp);
        TEST_ASSERT_EQUAL_STRING("hello from the HTTP/2 test server\n", body);
    }
    /* Still the first connection. */
    get(c, "/count", body, sizeof(body), &resp);
    TEST_ASSERT_EQUAL_STRING("7", body);
    http2_client_close(c);
}

TEST_CASE("live: http/2 gives up on a slow reply and keeps the connection", "[live]")
{
    char body[64];
    http_response_t resp;
    http2_client_t *c = open_client("http", LIVE_H2_PLAIN, 1500);
    const http_request_t slow = { .url = "/slow?ms=4000" };
    uint64_t start = osal_time_ms();
    TEST_ASSERT_FALSE(http2_client_request(c, &slow, &resp));
    TEST_ASSERT_EQUAL_STRING("timed out", net_last_error());
    TEST_ASSERT_UINT32_WITHIN(400, 1500, (uint32_t)(osal_time_ms() - start));
    TEST_ASSERT_EQUAL(0, http2_client_read(c, body, sizeof(body)));     /* nothing to read */
    /* The request was cancelled, the connection was not. */
    get(c, "/hello", body, sizeof(body), &resp);
    TEST_ASSERT_EQUAL_STRING("hello from the HTTP/2 test server\n", body);
    get(c, "/count", body, sizeof(body), &resp);
    TEST_ASSERT_EQUAL_STRING("3", body);
    http2_client_close(c);
}

TEST_CASE("live: http/2 connects again after the server says goodbye", "[live]")
{
    char body[64];
    http_response_t resp;
    http2_client_t *c = open_client("http", LIVE_H2_PLAIN, 5000);
    get(c, "/count", body, sizeof(body), &resp);
    TEST_ASSERT_EQUAL_STRING("1", body);
    /* The server answers, sends GOAWAY and closes the connection. */
    get(c, "/goaway", body, sizeof(body), &resp);
    TEST_ASSERT_EQUAL_STRING("goodbye\n", body);
    osal_sleep_ms(200);
    get(c, "/count", body, sizeof(body), &resp);
    TEST_ASSERT_EQUAL_STRING_MESSAGE("1", body, "expected a fresh connection");
    http2_client_close(c);
}

TEST_CASE("live: http/2 says when the server resets a request", "[live]")
{
    char body[64];
    http_response_t resp;
    http2_client_t *c = open_client("http", LIVE_H2_PLAIN, 5000);
    const http_request_t refused = { .url = "/reset" };
    TEST_ASSERT_FALSE(http2_client_request(c, &refused, &resp));
    TEST_ASSERT_EQUAL_STRING("the HTTP/2 stream was reset (REFUSED_STREAM)", net_last_error());
    const http_request_t broken = { .url = "/reset?code=2" };
    TEST_ASSERT_FALSE(http2_client_request(c, &broken, &resp));
    TEST_ASSERT_EQUAL_STRING("the HTTP/2 stream was reset (INTERNAL_ERROR)", net_last_error());
    /* Only the requests failed: the connection carries on. */
    get(c, "/count", body, sizeof(body), &resp);
    TEST_ASSERT_EQUAL_STRING("3", body);
    http2_client_close(c);
}

/* ---- Large bodies ------------------------------------------------------ */

static void report(const char *what, size_t bytes, unsigned ms)
{
    printf("%s: %u KB in %u ms = %u kbit/s\n", what, (unsigned)(bytes / 1000), ms,
           (unsigned)(bytes * 8 / (ms > 0 ? ms : 1)));
}

/* Download 200 KB of pattern bytes in pieces, then upload UP_SIZE bytes in
 * one request. Both are more than the 64 KB either side may send before
 * the other has to allow more (HTTP/2 flow control). */
static void down_and_up(const char *scheme, int port, const char *name)
{
    enum { CHUNK = 1024, DOWN_SIZE = 200000 };
    char text[48], want[48], what[40];
    http_response_t resp = { 0 };
    const uint8_t *up = _rodata_start;
    TEST_ASSERT_GREATER_OR_EQUAL(UP_SIZE, _rodata_end - _rodata_start);
    uint8_t *buf = malloc(CHUNK);
    TEST_ASSERT_NOT_NULL(buf);
    http2_client_t *c = open_client(scheme, port, 10000);

    const http_request_t down = { .url = "/big?size=200000" };
    uint64_t start = osal_time_ms();
    bool ok = http2_client_request(c, &down, &resp) && resp.status == 200;
    size_t got = 0;
    int n = 0;
    bool same = true;
    while (ok && (n = http2_client_read(c, buf, CHUNK)) > 0) {
        for (int i = 0; i < n; i++) {
            same = same && buf[i] == live_pattern(got + (size_t)i);
        }
        got += (size_t)n;
    }
    unsigned down_ms = (unsigned)(osal_time_ms() - start);
    free(buf);
    if (!ok || n != 0 || got != DOWN_SIZE || !same) {
        printf("download: %u bytes, last read %d, same %d: %s\n", (unsigned)got, n, same, net_last_error());
        http2_client_close(c);
        TEST_FAIL_MESSAGE("the download failed");
    }

    unsigned sum = 0;
    for (size_t i = 0; i < UP_SIZE; i++) {
        sum += up[i];
    }
    const http_request_t post = { .url = "/sum", .body = up, .body_len = UP_SIZE };
    start = osal_time_ms();
    ok = http2_client_request(c, &post, &resp) && http2_client_read_all(c, text, sizeof(text)) > 0;
    unsigned up_ms = (unsigned)(osal_time_ms() - start);
    http2_client_close(c);
    TEST_ASSERT_TRUE_MESSAGE(ok, net_last_error());
    snprintf(want, sizeof(want), "len=%u sum=%u", (unsigned)UP_SIZE, sum);
    TEST_ASSERT_EQUAL_STRING(want, text);

    snprintf(what, sizeof(what), "%s download", name);
    report(what, DOWN_SIZE, down_ms);
    snprintf(what, sizeof(what), "%s upload", name);
    report(what, UP_SIZE, up_ms);
}

TEST_CASE("live: http/2 200 KB down and 80 KB up without TLS", "[live]")
{
    down_and_up("http", LIVE_H2_PLAIN, "http/2");
}

TEST_CASE("live: http/2 200 KB down and 80 KB up over TLS", "[live]")
{
    live_need_tls();
    down_and_up("https", LIVE_H2, "http/2 over TLS");
    TEST_ASSERT_EQUAL(0, net_tls_open_count());
}

TEST_CASE("live: http/2 a reply that comes before the upload is finished", "[live]")
{
    char body[64];
    http_response_t resp;
    http2_client_t *c = open_client("http", LIVE_H2_PLAIN, 5000);
    /* The server answers as soon as it has the request's headers and does
     * not read the body. The client must take the reply and stop sending. */
    const http_request_t early = { .url = "/early", .body = _rodata_start, .body_len = UP_SIZE };
    bool ok = http2_client_request(c, &early, &resp);
    int n = ok ? http2_client_read_all(c, body, sizeof(body)) : -1;
    TEST_ASSERT_TRUE_MESSAGE(ok, net_last_error());
    TEST_ASSERT_EQUAL(200, resp.status);
    TEST_ASSERT_EQUAL_MESSAGE(12, n, net_last_error());
    TEST_ASSERT_EQUAL_STRING("early reply\n", body);
    /* And the connection is still in step. */
    get(c, "/hello", body, sizeof(body), &resp);
    TEST_ASSERT_EQUAL_STRING("hello from the HTTP/2 test server\n", body);
    http2_client_close(c);
}

/* ---- Servers that are not what was asked for --------------------------- */

TEST_CASE("live: http/2 refuses servers that do not speak HTTP/2", "[live]")
{
    char url[96];
    /* An HTTP/1.1 server: the first bytes of its answer show it. */
    live_url(url, sizeof(url), "http", LIVE_HTTP, "");
    TEST_ASSERT_NULL(http2_client_open(url, 5000));
    TEST_ASSERT_EQUAL_STRING("the server does not speak HTTP/2 on this port", net_last_error());
    /* The echo server sends our own first bytes back. */
    live_url(url, sizeof(url), "http", LIVE_ECHO, "");
    TEST_ASSERT_NULL(http2_client_open(url, 5000));
    TEST_ASSERT_EQUAL_STRING("the server does not speak HTTP/2 on this port", net_last_error());
    /* This port closes every connection at once. Whether that is seen as
     * a close or as a reset depends on timing, so the words are only shown. */
    live_url(url, sizeof(url), "http", LIVE_ECHO + 1, "");
    TEST_ASSERT_NULL(http2_client_open(url, 5000));
    printf("server closes at once: %s\n", net_last_error());
    /* This port takes what it is sent and never answers. */
    live_url(url, sizeof(url), "http", LIVE_ECHO + 2, "");
    uint64_t start = osal_time_ms();
    TEST_ASSERT_NULL(http2_client_open(url, 1500));
    TEST_ASSERT_EQUAL_STRING("timed out", net_last_error());
    TEST_ASSERT_UINT32_WITHIN(400, 1500, (uint32_t)(osal_time_ms() - start));
    /* Nothing listens here. */
    live_url(url, sizeof(url), "http", LIVE_ECHO + 3, "");
    TEST_ASSERT_NULL(http2_client_open(url, 5000));
    TEST_ASSERT_EQUAL_STRING("connection refused", net_last_error());
}

TEST_CASE("live: http/2 over TLS needs the server's agreement and a good certificate", "[live]")
{
    char url[96];
    live_need_tls();
    /* With TLS, the handshake tells: this server offers HTTP/1.1 only. */
    live_url(url, sizeof(url), "https", LIVE_HTTPS, "");
    TEST_ASSERT_NULL(http2_client_open(url, 10000));
    TEST_ASSERT_EQUAL_STRING("the server does not speak HTTP/2 on this port", net_last_error());
    /* The certificate is checked as for any TLS connection. */
    live_url(url, sizeof(url), "https", LIVE_WRONG_HOST, "");
    TEST_ASSERT_NULL(http2_client_open(url, 10000));
    TEST_ASSERT_EQUAL_STRING("certificate is for a different host", net_last_error());
    TEST_ASSERT_EQUAL(0, net_tls_open_count());
}

/* ---- Cost -------------------------------------------------------------- */

TEST_CASE("live: http/2 connection time and memory", "[live]")
{
    live_need_tls();
    char body[64];
    http_response_t resp;
    /* Once before measuring, so that what is set up at first use is not counted. */
    http2_client_t *c = open_client("https", LIVE_H2, 10000);
    http2_client_close(c);
    osal_sleep_ms(300);

    size_t before = heap_caps_get_free_size(MALLOC_CAP_8BIT);
    c = open_client("http", LIVE_H2_PLAIN, 10000);
    size_t plain = heap_caps_get_free_size(MALLOC_CAP_8BIT);
    get(c, "/hello", body, sizeof(body), &resp);
    http2_client_close(c);
    osal_sleep_ms(300);

    size_t before_tls = heap_caps_get_free_size(MALLOC_CAP_8BIT);
    uint64_t start = osal_time_ms();
    c = open_client("https", LIVE_H2, 10000);
    unsigned ms = (unsigned)(osal_time_ms() - start);
    size_t tls = heap_caps_get_free_size(MALLOC_CAP_8BIT);
    get(c, "/hello", body, sizeof(body), &resp);
    http2_client_close(c);
    osal_sleep_ms(300);
    size_t after = heap_caps_get_free_size(MALLOC_CAP_8BIT);

    printf("HTTP/2 client open: %u bytes of heap without TLS, %u with TLS (connect and handshake %u ms)\n"
           "  heap free: %u before, %u after both were closed, largest block %u\n",
           (unsigned)(before - plain), (unsigned)(before_tls - tls), ms,
           (unsigned)before, (unsigned)after, (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
    TEST_ASSERT_EQUAL(0, net_tls_open_count());
    /* Closed connections must give their memory back (lwIP keeps a little
     * for each for a while). */
    TEST_ASSERT_GREATER_THAN_MESSAGE(before, after + 2048, "memory was not given back");
}

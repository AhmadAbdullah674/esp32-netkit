/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/* net_http and net_tls against the test servers on the computer
 * (tools/test_server.py). Wi-Fi is already connected. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "live.h"
#include "net_http.h"
#include "net_socket.h"
#include "net_time.h"
#include "net_tls.h"
#include "osal.h"
#include "storage.h"
#include "unity.h"

extern const char root_ca_pem[] asm("_binary_root_ca_pem_start");
extern const char board_pem[] asm("_binary_board_pem_start");
extern const char board_key[] asm("_binary_board_key_start");

void live_url(char *url, size_t cap, const char *scheme, int port_offset, const char *path)
{
    static char host[64];
    static int port;
    if (port == 0) {
        TEST_ASSERT_TRUE_MESSAGE(storage_kv_get("test.host", host, sizeof(host)),
                                 "setting test.host missing; run through ./run.sh integration");
        port = storage_kv_get_int("test.port", 7777);
    }
    snprintf(url, cap, "%s://%s:%d%s", scheme, host, port + port_offset, path);
}

void live_need_tls(void)
{
    static bool ready;
    if (ready) {
        return;
    }
    /* The certificates go where apps keep theirs, and net_tls reads them from there. */
    TEST_ASSERT_TRUE(storage_write(STORAGE_PATH_ROOT_CA, root_ca_pem, strlen(root_ca_pem)));
    TEST_ASSERT_TRUE(storage_write(STORAGE_PATH_SERVER_CERT, board_pem, strlen(board_pem)));
    TEST_ASSERT_TRUE(storage_write(STORAGE_PATH_SERVER_KEY, board_key, strlen(board_key)));
    TEST_ASSERT_TRUE_MESSAGE(net_tls_reload_ca(), net_last_error());

    if (!net_time_is_set()) {
        uint64_t start = osal_time_ms();
        TEST_ASSERT_TRUE_MESSAGE(net_time_sync(15000), "no answer from " NET_TIME_DEFAULT_SERVER);
        char now[32];
        net_time_text(now, sizeof(now));
        printf("clock set in %u ms: %s\n", (unsigned)(osal_time_ms() - start), now);
    }
    ready = true;
}

TEST_CASE("live: the clock is set from the internet", "[live]")
{
    live_need_tls();
    TEST_ASSERT_TRUE(net_time_is_set());
    TEST_ASSERT_GREATER_THAN(1765000000, (uint32_t)net_time_now());     /* after December 2025 */
}

/* ---- http:// ----------------------------------------------------------- */

static void get_and_post(const char *scheme, int port)
{
    char url[96], body[128];
    http_response_t resp;

    live_url(url, sizeof(url), scheme, port, "/hello");
    int n = http_get(url, body, sizeof(body), &resp);
    TEST_ASSERT_GREATER_OR_EQUAL_MESSAGE(0, n, net_last_error());
    TEST_ASSERT_EQUAL(200, resp.status);
    TEST_ASSERT_EQUAL_STRING("hello from the test server\n", body);

    live_url(url, sizeof(url), scheme, port, "/echo");
    n = http_post(url, "text/plain", "from the board", 14, body, sizeof(body), &resp);
    TEST_ASSERT_EQUAL_MESSAGE(14, n, net_last_error());
    TEST_ASSERT_EQUAL_STRING("from the board", body);

    live_url(url, sizeof(url), scheme, port, "/chunked");
    n = http_get(url, body, sizeof(body), &resp);
    TEST_ASSERT_GREATER_OR_EQUAL_MESSAGE(0, n, net_last_error());
    TEST_ASSERT_EQUAL(-1, resp.content_length);
    TEST_ASSERT_EQUAL_STRING("chunk one, chunk two, chunk three", body);

    live_url(url, sizeof(url), scheme, port, "/until-close");
    n = http_get(url, body, sizeof(body), &resp);
    TEST_ASSERT_GREATER_OR_EQUAL_MESSAGE(0, n, net_last_error());
    TEST_ASSERT_EQUAL_STRING("the body ends when the connection closes", body);
}

TEST_CASE("live: http GET, POST, chunked and unmarked bodies", "[live]")
{
    get_and_post("http", LIVE_HTTP);
}

TEST_CASE("live: http statuses, redirect, 100 Continue", "[live]")
{
    char url[96], body[64], value[48];
    http_response_t resp;

    live_url(url, sizeof(url), "http", LIVE_HTTP, "/status?code=404");
    TEST_ASSERT_GREATER_THAN_MESSAGE(0, http_get(url, body, sizeof(body), &resp), net_last_error());
    TEST_ASSERT_EQUAL(404, resp.status);
    TEST_ASSERT_EQUAL_STRING("status 404", body);

    live_url(url, sizeof(url), "http", LIVE_HTTP, "/status?code=204");
    TEST_ASSERT_EQUAL_MESSAGE(0, http_get(url, body, sizeof(body), &resp), net_last_error());
    TEST_ASSERT_EQUAL(204, resp.status);

    live_url(url, sizeof(url), "http", LIVE_HTTP, "/continue-first");
    TEST_ASSERT_GREATER_THAN_MESSAGE(0, http_get(url, body, sizeof(body), &resp), net_last_error());
    TEST_ASSERT_EQUAL(200, resp.status);
    TEST_ASSERT_EQUAL_STRING("after the continue", body);

    /* Redirects are reported, not followed. */
    live_url(url, sizeof(url), "http", LIVE_HTTP, "");
    http_client_t *c = http_client_open(url, 5000);
    TEST_ASSERT_NOT_NULL_MESSAGE(c, net_last_error());
    const http_request_t req = { .url = "/redirect" };
    TEST_ASSERT_TRUE_MESSAGE(http_client_request(c, &req, &resp), net_last_error());
    TEST_ASSERT_EQUAL(302, resp.status);
    TEST_ASSERT_TRUE(http_client_header(c, "Location", value, sizeof(value)));
    TEST_ASSERT_EQUAL_STRING("/hello", value);
    http_client_close(c);
}

TEST_CASE("live: http keep-alive, and reconnecting after the server hangs up", "[live]")
{
    char url[96], body[512], want[112];
    http_response_t resp;
    live_url(url, sizeof(url), "http", LIVE_HTTP, "");
    http_client_t *c = http_client_open(url, 5000);
    TEST_ASSERT_NOT_NULL_MESSAGE(c, net_last_error());

    /* /count tells how many requests the connection has served. */
    const http_request_t count = { .url = "/count" };
    for (int i = 1; i <= 3; i++) {
        TEST_ASSERT_TRUE_MESSAGE(http_client_request(c, &count, &resp), net_last_error());
        TEST_ASSERT_EQUAL(1, http_client_read_all(c, body, sizeof(body)));
        TEST_ASSERT_EQUAL('0' + i, body[0]);
    }
    /* The server answers, then drops the connection without saying so. */
    const http_request_t last = { .url = "/count?close=1" };
    TEST_ASSERT_TRUE(http_client_request(c, &last, &resp));
    TEST_ASSERT_EQUAL(1, http_client_read_all(c, body, sizeof(body)));
    TEST_ASSERT_EQUAL('4', body[0]);
    osal_sleep_ms(200);
    TEST_ASSERT_TRUE_MESSAGE(http_client_request(c, &count, &resp), net_last_error());
    TEST_ASSERT_EQUAL(1, http_client_read_all(c, body, sizeof(body)));
    TEST_ASSERT_EQUAL_MESSAGE('1', body[0], "expected a fresh connection");

    /* What the server saw of our request headers. */
    const http_request_t headers = { .url = "/headers", .headers = "X-Token: abc123\r\n" };
    TEST_ASSERT_TRUE(http_client_request(c, &headers, &resp));
    TEST_ASSERT_GREATER_THAN(0, http_client_read_all(c, body, sizeof(body)));
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(body, "x-token=abc123\n"), body);
    live_url(url, sizeof(url), "host=", LIVE_HTTP, "\n");     /* "host=://a.b.c.d:7781\n" */
    snprintf(want, sizeof(want), "host=%s", url + 8);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(body, want), body);
    http_client_close(c);
}

TEST_CASE("live: http client goes to another server when a full URL names one", "[live]")
{
    char url[96], body[16];
    http_response_t resp;
    live_need_tls();
    live_url(url, sizeof(url), "https", LIVE_HTTPS, "");
    http_client_t *c = http_client_open(url, 10000);
    TEST_ASSERT_NOT_NULL_MESSAGE(c, net_last_error());

    /* /count tells how many requests the connection has served. */
    const http_request_t count = { .url = "/count" };
    for (int i = 1; i <= 2; i++) {
        TEST_ASSERT_TRUE_MESSAGE(http_client_request(c, &count, &resp), net_last_error());
        TEST_ASSERT_EQUAL(1, http_client_read_all(c, body, sizeof(body)));
        TEST_ASSERT_EQUAL('0' + i, body[0]);
    }
    /* The same path on the plain server: a new connection, so the count starts again. */
    live_url(url, sizeof(url), "http", LIVE_HTTP, "/count");
    const http_request_t elsewhere = { .url = url };
    TEST_ASSERT_TRUE_MESSAGE(http_client_request(c, &elsewhere, &resp), net_last_error());
    TEST_ASSERT_EQUAL(1, http_client_read_all(c, body, sizeof(body)));
    TEST_ASSERT_EQUAL_MESSAGE('1', body[0], "the request went to the old server");
    TEST_ASSERT_EQUAL(0, net_tls_open_count());
    /* A path alone now means the new server. */
    TEST_ASSERT_TRUE_MESSAGE(http_client_request(c, &count, &resp), net_last_error());
    TEST_ASSERT_EQUAL(1, http_client_read_all(c, body, sizeof(body)));
    TEST_ASSERT_EQUAL('2', body[0]);
    http_client_close(c);
}

TEST_CASE("live: http gives up on a server that does not answer", "[live]")
{
    char url[96];
    http_response_t resp;
    live_url(url, sizeof(url), "http", LIVE_HTTP, "");
    http_client_t *c = http_client_open(url, 1500);
    TEST_ASSERT_NOT_NULL_MESSAGE(c, net_last_error());
    const http_request_t req = { .url = "/slow" };
    uint64_t start = osal_time_ms();
    TEST_ASSERT_FALSE(http_client_request(c, &req, &resp));
    TEST_ASSERT_EQUAL_STRING("timed out", net_last_error());
    TEST_ASSERT_UINT32_WITHIN(400, 1500, (uint32_t)(osal_time_ms() - start));
    http_client_close(c);
}

/* Download size pattern bytes from path, checking each. Returns the time taken. */
static unsigned download(const char *scheme, int port, const char *path, size_t size)
{
    enum { CHUNK = 1024 };
    char url[96];
    uint8_t *buf = malloc(CHUNK);
    TEST_ASSERT_NOT_NULL(buf);
    live_url(url, sizeof(url), scheme, port, path);
    http_client_t *c = http_client_open(url, 10000);
    http_response_t resp = { 0 };
    const http_request_t req = { .url = url };
    uint64_t start = osal_time_ms();
    bool ok = c != NULL && http_client_request(c, &req, &resp) && resp.status == 200;
    size_t got = 0;
    int n = 0;
    bool same = true;
    while (ok && (n = http_client_read(c, buf, CHUNK)) > 0) {
        for (int i = 0; i < n; i++) {
            same = same && buf[i] == live_pattern(got + (size_t)i);
        }
        got += (size_t)n;
    }
    unsigned ms = (unsigned)(osal_time_ms() - start);
    http_client_close(c);
    free(buf);
    TEST_ASSERT_TRUE_MESSAGE(ok && n == 0, net_last_error());
    TEST_ASSERT_EQUAL(size, got);
    TEST_ASSERT_TRUE_MESSAGE(same, "data changed on the way");
    return ms;
}

/* Upload size pattern bytes in pieces; the server answers with their count and sum. */
static unsigned upload(const char *scheme, int port, size_t size)
{
    enum { CHUNK = 1024 };
    char url[96], text[48], want[48];
    uint8_t *buf = malloc(CHUNK);
    TEST_ASSERT_NOT_NULL(buf);
    live_url(url, sizeof(url), scheme, port, "/sum");
    http_client_t *c = http_client_open(url, 10000);
    http_response_t resp = { 0 };
    const http_request_t req = { .method = "POST", .url = url, .body_len = size };
    unsigned sum = 0;
    uint64_t start = osal_time_ms();
    bool ok = c != NULL && http_client_begin(c, &req);
    for (size_t sent = 0; ok && sent < size;) {
        size_t n = size - sent < CHUNK ? size - sent : CHUNK;
        for (size_t i = 0; i < n; i++) {
            buf[i] = live_pattern(sent + i);
            sum += buf[i];
        }
        ok = http_client_write(c, buf, n);
        sent += n;
    }
    ok = ok && http_client_finish(c, &resp) && http_client_read_all(c, text, sizeof(text)) > 0;
    unsigned ms = (unsigned)(osal_time_ms() - start);
    http_client_close(c);
    free(buf);
    TEST_ASSERT_TRUE_MESSAGE(ok, net_last_error());
    snprintf(want, sizeof(want), "len=%u sum=%u", (unsigned)size, sum);
    TEST_ASSERT_EQUAL_STRING(want, text);
    return ms;
}

static void report(const char *what, size_t bytes, unsigned ms)
{
    printf("%s: %u KB in %u ms = %u kbit/s\n", what, (unsigned)(bytes / 1000), ms,
           (unsigned)(bytes * 8 / (ms > 0 ? ms : 1)));
}

TEST_CASE("live: http 200 KB down and up in pieces", "[live]")
{
    report("http download", 200000, download("http", LIVE_HTTP, "/big?size=200000", 200000));
    report("http download, chunked", 50000, download("http", LIVE_HTTP, "/big-chunked?size=50000", 50000));
    report("http upload", 200000, upload("http", LIVE_HTTP, 200000));
}

/* ---- https:// ---------------------------------------------------------- */

TEST_CASE("live: https GET, POST, chunked and unmarked bodies", "[live]")
{
    live_need_tls();
    get_and_post("https", LIVE_HTTPS);
}

TEST_CASE("live: https handshake time and memory", "[live]")
{
    live_need_tls();
    char url[96], body[64];
    http_response_t resp;
    live_url(url, sizeof(url), "https", LIVE_HTTPS, "/hello");
    TEST_ASSERT_GREATER_THAN_MESSAGE(0, http_get(url, body, sizeof(body), &resp), net_last_error());
    osal_sleep_ms(300);

    size_t before = heap_caps_get_free_size(MALLOC_CAP_8BIT);
    size_t low_before = heap_caps_get_minimum_free_size(MALLOC_CAP_8BIT);
    uint64_t start = osal_time_ms();
    http_client_t *c = http_client_open(url, 10000);
    unsigned ms = (unsigned)(osal_time_ms() - start);
    TEST_ASSERT_NOT_NULL_MESSAGE(c, net_last_error());
    size_t open = heap_caps_get_free_size(MALLOC_CAP_8BIT);
    size_t low = heap_caps_get_minimum_free_size(MALLOC_CAP_8BIT);
    printf("TLS connection to the computer: connect and handshake %u ms\n"
           "  heap free: %u before, %u with the connection open (it uses %u), largest block %u\n",
           ms, (unsigned)before, (unsigned)open, (unsigned)(before - open),
           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
    if (low < low_before) {
        printf("  lowest during the handshake: %u (%u below the open connection)\n",
               (unsigned)low, (unsigned)(open - low));
    } else {
        printf("  lowest since boot is still %u, so the handshake stayed above that\n", (unsigned)low);
    }
    const http_request_t req = { .url = "/count" };
    TEST_ASSERT_TRUE_MESSAGE(http_client_request(c, &req, &resp), net_last_error());
    TEST_ASSERT_EQUAL(1, http_client_read_all(c, body, sizeof(body)));
    http_client_close(c);
    TEST_ASSERT_EQUAL(0, net_tls_open_count());
}

TEST_CASE("live: https 200 KB down and up in pieces", "[live]")
{
    live_need_tls();
    report("https download", 200000, download("https", LIVE_HTTPS, "/big?size=200000", 200000));
    report("https upload", 200000, upload("https", LIVE_HTTPS, 200000));
}

static void expect_refused(int port, const char *why)
{
    char url[96], body[64];
    live_need_tls();
    live_url(url, sizeof(url), "https", port, "/hello");
    TEST_ASSERT_EQUAL_MESSAGE(HTTP_ERROR, http_get(url, body, sizeof(body), NULL),
                              "connected to a server whose certificate is not acceptable");
#if CONFIG_NET_HTTP_IMPL_ESPRESSIF && !CONFIG_MBEDTLS_SSL_KEEP_PEER_CERTIFICATE
    /* Espressif's TLS layer refuses just the same, but cannot say why
     * unless the certificate is kept in memory. */
    (void)why;
    TEST_ASSERT_EQUAL_STRING_LEN("certificate not accepted", net_last_error(), 24);
#else
    TEST_ASSERT_EQUAL_STRING(why, net_last_error());
#endif
    TEST_ASSERT_EQUAL(0, net_tls_open_count());
}

/* Headers of TLS records arrive in parts, in the handshake and in the
 * replies. With CONFIG_MBEDTLS_DYNAMIC_BUFFER=y ("./run.sh integration
 * stress") this fails unless net_tls holds them back until they are whole. */
TEST_CASE("live: https through a connection that delivers a few bytes at a time", "[live]")
{
    char url[96], body[128], want[16];
    http_response_t resp;
    live_need_tls();
    live_url(url, sizeof(url), "https", LIVE_SPLIT, "");
    http_client_t *c = http_client_open(url, 20000);
    TEST_ASSERT_NOT_NULL_MESSAGE(c, net_last_error());
    for (int i = 1; i <= 5; i++) {
        const http_request_t req = { .url = "/count" };
        TEST_ASSERT_TRUE_MESSAGE(http_client_request(c, &req, &resp), net_last_error());
        TEST_ASSERT_GREATER_THAN_MESSAGE(0, http_client_read_all(c, body, sizeof(body)), net_last_error());
        snprintf(want, sizeof(want), "%d", i);
        TEST_ASSERT_EQUAL_STRING_MESSAGE(want, body, "not the same connection");
    }
    http_client_close(c);
}

/* A handshake that TLS allows, but in which the client reads two records
 * one after the other into the same buffer, the second longer than the
 * first. */
static void expect_fits_or_refused(int port)
{
    char url[96], body[64];
    live_need_tls();
    live_url(url, sizeof(url), "https", port, "/hello");
    int n = http_get(url, body, sizeof(body), NULL);
#if CONFIG_MBEDTLS_DYNAMIC_BUFFER
    /* The second does not fit the buffer that ESP-IDF made for the first.
     * net_tls must notice, or it is written over other memory. */
    TEST_ASSERT_EQUAL(HTTP_ERROR, n);
    TEST_ASSERT_EQUAL_STRING("a TLS record does not fit its buffer (CONFIG_MBEDTLS_DYNAMIC_BUFFER)",
                             net_last_error());
#else
    TEST_ASSERT_GREATER_THAN_MESSAGE(0, n, net_last_error());
    TEST_ASSERT_EQUAL_STRING("hello from the test server\n", body);
#endif
    TEST_ASSERT_TRUE_MESSAGE(heap_caps_check_integrity_all(true), "the heap is damaged");
    TEST_ASSERT_EQUAL(0, net_tls_open_count());
}

TEST_CASE("live: https with the server's certificate in two TLS records", "[live]")
{
    expect_fits_or_refused(LIVE_TWO_RECORDS);
}

/* A warning is a record that a client reads past. Some servers send this
 * one early in the handshake when they do not know the host name asked
 * for; here it comes directly before the certificate, which is longer. */
TEST_CASE("live: https with a warning before the server's certificate", "[live]")
{
    expect_fits_or_refused(LIVE_WARNING);
}

/* With CONFIG_MBEDTLS_DYNAMIC_BUFFER=y net_tls offers no cipher suites with
 * CBC (net_tls_dynamic.c says why), so it has none in common with this
 * server. Without the option the same request works: the refusal is the
 * kit's choice and nothing is wrong with the server. */
TEST_CASE("live: https to a server that knows only CBC cipher suites", "[live]")
{
    char url[96], body[64];
    live_need_tls();
    live_url(url, sizeof(url), "https", LIVE_CBC_ONLY, "/hello");
    int n = http_get(url, body, sizeof(body), NULL);
#if CONFIG_MBEDTLS_DYNAMIC_BUFFER
    TEST_ASSERT_EQUAL_MESSAGE(HTTP_ERROR, n, "connected with a cipher suite that net_tls should not offer");
    TEST_ASSERT_EQUAL_STRING("the server refused the TLS handshake; it may need a CBC cipher suite, "
                             "which net_tls leaves out with CONFIG_MBEDTLS_DYNAMIC_BUFFER", net_last_error());
#else
    TEST_ASSERT_GREATER_THAN_MESSAGE(0, n, net_last_error());
    TEST_ASSERT_EQUAL_STRING("hello from the test server\n", body);
#endif
    TEST_ASSERT_TRUE_MESSAGE(heap_caps_check_integrity_all(true), "the heap is damaged");
    TEST_ASSERT_EQUAL(0, net_tls_open_count());
}

/* One bit of the reply is wrong when it arrives. The record's checksum
 * shows that, and mbedTLS tells the server so before it gives up. With
 * CONFIG_MBEDTLS_DYNAMIC_BUFFER=y that message is 2 bytes longer than
 * ESP-IDF's send buffer; they fall into what the heap adds to the block
 * (net_tls_dynamic.c), so this test is not for a build in which the heap
 * checks the bytes behind each block (CONFIG_HEAP_POISONING_LIGHT). */
TEST_CASE("live: https with a damaged TLS record ends that connection and nothing else", "[live]")
{
    char url[96], body[64];
    live_need_tls();
    live_url(url, sizeof(url), "https", LIVE_DAMAGED, "/hello");
    TEST_ASSERT_EQUAL_MESSAGE(HTTP_ERROR, http_get(url, body, sizeof(body), NULL),
                              "took a reply whose checksum is wrong");
#if !CONFIG_NET_HTTP_IMPL_ESPRESSIF
    TEST_ASSERT_EQUAL_STRING("TLS receive failed (-0x7180)", net_last_error());    /* mbedTLS: invalid MAC */
#endif
    TEST_ASSERT_TRUE_MESSAGE(heap_caps_check_integrity_all(true), "the heap is damaged");
    TEST_ASSERT_EQUAL(0, net_tls_open_count());

    live_url(url, sizeof(url), "https", LIVE_HTTPS, "/hello");
    TEST_ASSERT_GREATER_THAN_MESSAGE(0, http_get(url, body, sizeof(body), NULL), net_last_error());
    TEST_ASSERT_EQUAL_STRING("hello from the test server\n", body);
    TEST_ASSERT_TRUE_MESSAGE(heap_caps_check_integrity_all(true), "the heap is damaged");
    TEST_ASSERT_EQUAL(0, net_tls_open_count());
}

TEST_CASE("live: https refuses a certificate from an unknown issuer", "[live]")
{
    expect_refused(LIVE_WRONG_ISSUER, "unknown certificate issuer");
}

TEST_CASE("live: https refuses a certificate for another host", "[live]")
{
    expect_refused(LIVE_WRONG_HOST, "certificate is for a different host");
}

TEST_CASE("live: https refuses an expired certificate", "[live]")
{
    expect_refused(LIVE_EXPIRED, "certificate expired");
}

TEST_CASE("live: https to a port without TLS fails cleanly", "[live]")
{
    char url[96], body[64];
    live_need_tls();
    live_url(url, sizeof(url), "https", LIVE_ECHO + 1, "/");     /* this port closes at once */
    TEST_ASSERT_EQUAL(HTTP_ERROR, http_get(url, body, sizeof(body), NULL));
    printf("server closes at once: %s\n", net_last_error());
    live_url(url, sizeof(url), "https", LIVE_ECHO, "/");         /* this port echoes our own bytes */
    TEST_ASSERT_EQUAL(HTTP_ERROR, http_get(url, body, sizeof(body), NULL));
    printf("server is not TLS: %s\n", net_last_error());
    TEST_ASSERT_EQUAL(0, net_tls_open_count());
}

/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/*
 * Pages from a public web site over HTTPS, fetched as curl would:
 *
 *     curl -s -o /dev/null -D - \
 *          -w "headers: %{size_header} bytes\nbody:    %{size_download} bytes\n" https://google.com
 *
 * The reply's status line and headers are printed as the server sent them,
 * then their size and the size of the body, which is read and thrown away.
 *
 * Beyond the integration tests this needs: a name looked up in the public
 * DNS, a certificate chain from a public authority (checked against
 * ../root_ca.pem, which ./run.sh internet stores on the board), and the
 * reply of a server that is not ours.
 */
#include <stdio.h>
#include <string.h>

#include "net_http.h"
#include "net_socket.h"
#include "osal.h"
#include "unity.h"

#define TIMEOUT_MS  20000

typedef struct {
    int status;
    long content_length;        /* as announced; -1 if the server did not say */
    size_t head_bytes;
    long body_bytes;
} fetched_t;

/* GET url, print the reply's headers and the two sizes. */
static void fetch(const char *url, fetched_t *got)
{
    static char piece[1024];
    http_response_t resp;
    size_t head_len = 0;
    int n;

    uint64_t start = osal_time_ms();
    http_client_t *c = http_client_open(url, TIMEOUT_MS);
    TEST_ASSERT_NOT_NULL_MESSAGE(c, net_last_error());
    uint32_t connect_ms = (uint32_t)(osal_time_ms() - start);

    /* A User-Agent of our own, so the request says nothing about this project. */
    const http_request_t req = { .url = url, .headers = "User-Agent: esp32\r\n" };
    if (!http_client_request(c, &req, &resp)) {
        http_client_close(c);
        TEST_FAIL_MESSAGE(net_last_error());
    }
    const char *head = http_client_head(c, &head_len);
    printf("\n> GET %s\n", url);
    if (head != NULL) {
        fwrite(head, 1, head_len, stdout);
    }
    /* head points into the client and is gone once the client is closed. */
    bool head_complete = head != NULL && head_len > 16 && memcmp(head, "HTTP/1.", 7) == 0 &&
                         memcmp(head + head_len - 4, "\r\n\r\n", 4) == 0;

    got->body_bytes = 0;
    while ((n = http_client_read(c, piece, sizeof(piece))) > 0) {
        got->body_bytes += n;
    }
    uint32_t total_ms = (uint32_t)(osal_time_ms() - start);
    http_client_close(c);
    TEST_ASSERT_EQUAL_MESSAGE(0, n, net_last_error());

    got->status = resp.status;
    got->content_length = resp.content_length;
    got->head_bytes = head_len;
    printf("headers: %u bytes\n", (unsigned)head_len);
    printf("body:    %ld bytes\n", got->body_bytes);
    printf("time:    %u ms to connect (name lookup, TCP, TLS), %u ms in all\n",
           (unsigned)connect_ms, (unsigned)total_ms);

    TEST_ASSERT_TRUE_MESSAGE(head_complete, "the headers are not complete");
}

TEST_CASE("internet: https get to google.com shows the reply headers", "[internet]")
{
    fetched_t got;
    fetch("https://google.com/", &got);

    /* google.com answers, usually with a redirect to www.google.com and a few lines of HTML. */
    TEST_ASSERT_TRUE(got.status >= 200 && got.status < 400);
    if (got.content_length >= 0) {
        TEST_ASSERT_EQUAL(got.content_length, got.body_bytes);
    }
}

TEST_CASE("internet: https get of a whole page (www.google.com)", "[internet]")
{
    fetched_t got;
    fetch("https://www.google.com/", &got);

    /* The home page: tens of KB, sent in chunks of unknown total length. */
    TEST_ASSERT_EQUAL(200, got.status);
    TEST_ASSERT_GREATER_THAN(1000, got.body_bytes);
}

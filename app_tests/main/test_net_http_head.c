/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/*
 * Two details of the HTTP client that the internet tests rely on: the
 * reply's status line and headers as the server sent them, and a
 * User-Agent line of the caller's own. Client and server are both on this
 * board (127.0.0.1).
 */
#include <string.h>

#include "net_http.h"
#include "net_http_server.h"
#include "net_socket.h"
#include "unity.h"

#define PORT  8086
#define BASE  "http://127.0.0.1:8086"

/* Replies with the User-Agent the request came with. */
static void on_agent(http_req_t *req, void *arg)
{
    char agent[64] = "(none)";
    (void)arg;
    http_req_header(req, "User-Agent", agent, sizeof(agent));
    http_reply_text(req, 200, agent);
}

static const http_route_t routes[] = {
    { "GET", "/agent", on_agent, NULL },
};

TEST_CASE("http: reply headers as sent, and a User-Agent of the caller's own", "[http]")
{
    static const char first_line[] = "HTTP/1.1 200 OK\r\n";
    const http_server_config_t cfg = { .routes = routes, .route_count = 1, .port = PORT, .timeout_ms = 5000 };
    http_response_t resp;
    char body[64], value[16];
    size_t len = 99, len_after = 0;

    TEST_ASSERT_TRUE(net_stack_init());
    http_server_t *server = http_server_start(&cfg);
    TEST_ASSERT_NOT_NULL_MESSAGE(server, net_last_error());
    http_client_t *c = http_client_open(BASE, 5000);
    TEST_ASSERT_NOT_NULL_MESSAGE(c, net_last_error());

    /* Before any request there is nothing to show. */
    TEST_ASSERT_NULL(http_client_head(c, &len));
    TEST_ASSERT_EQUAL(0, len);
    TEST_ASSERT_NULL(http_client_head(NULL, NULL));

    /* The whole head: status line first, empty line last. */
    const http_request_t plain = { .url = "/agent" };
    TEST_ASSERT_TRUE_MESSAGE(http_client_request(c, &plain, &resp), net_last_error());
    const char *head = http_client_head(c, &len);
    TEST_ASSERT_NOT_NULL(head);
    TEST_ASSERT_GREATER_THAN(sizeof(first_line) + 20, len);
    TEST_ASSERT_EQUAL_MEMORY(first_line, head, sizeof(first_line) - 1);
    TEST_ASSERT_EQUAL_MEMORY("\r\n\r\n", head + len - 4, 4);
    TEST_ASSERT_TRUE(http_client_header(c, "Content-Length", value, sizeof(value)));

    /* Reading the body does not disturb it. The client named itself. */
    TEST_ASSERT_GREATER_THAN(0, http_client_read_all(c, body, sizeof(body)));
    TEST_ASSERT_EQUAL_STRING("esp32-netkit", body);
    TEST_ASSERT_EQUAL_PTR(head, http_client_head(c, &len_after));
    TEST_ASSERT_EQUAL(len, len_after);
    TEST_ASSERT_EQUAL_MEMORY(first_line, head, sizeof(first_line) - 1);

    /* A User-Agent line among the caller's headers takes its place. */
    const http_request_t own = { .url = "/agent", .headers = "X-Other: 1\r\nuser-agent: mine/1.0\r\n" };
    TEST_ASSERT_TRUE_MESSAGE(http_client_request(c, &own, &resp), net_last_error());
    TEST_ASSERT_GREATER_THAN(0, http_client_read_all(c, body, sizeof(body)));
    TEST_ASSERT_EQUAL_STRING("mine/1.0", body);

    http_client_close(c);
    TEST_ASSERT_TRUE(http_server_stop(server));
}

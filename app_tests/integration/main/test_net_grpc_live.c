/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/* net_grpc against the gRPC test server on the computer
 * (tools/grpc_server.py, built on Google's gRPC library). The service is
 * described in kit_test.proto; the build turns that into kit_test.pb.h.
 * Wi-Fi is already connected. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "kit_test.pb.h"
#include "live.h"
#include "net_grpc.h"
#include "net_socket.h"
#include "net_tls.h"
#include "osal.h"
#include "unity.h"

static grpc_channel_t *open_channel(const char *scheme, int port, uint32_t timeout_ms)
{
    char url[96];
    live_url(url, sizeof(url), scheme, port, "");
    grpc_channel_t *ch = grpc_open(url, timeout_ms);
    TEST_ASSERT_NOT_NULL_MESSAGE(ch, net_last_error());
    return ch;
}

/* A message with a value in every field; seed makes each one different. */
static void fill_sample(kittest_Sample *s, int seed)
{
    *s = (kittest_Sample)kittest_Sample_init_zero;
    s->i32 = -5 - seed;
    s->s32 = -7;
    s->u64 = (1ULL << 40) + (unsigned)seed;
    s->s64 = -(1LL << 40);
    s->flag = true;
    s->f = 1.5f;
    s->d = 2.25;
    snprintf(s->text, sizeof(s->text), "text number %d", seed);
    s->data.size = 3;
    memcpy(s->data.bytes, "\x00\x01\xff", 3);
    s->color = kittest_Color_BLUE;
    s->numbers_count = 3;
    s->numbers[0] = 1;
    s->numbers[1] = -2;
    s->numbers[2] = 3 + seed;
    s->has_inner = true;
    s->inner.a = 9;
    strcpy(s->inner.b, "in");
    s->fx = 0xdeadbeef;
}

static void check_sample(const kittest_Sample *want, const kittest_Sample *got)
{
    TEST_ASSERT_EQUAL(want->i32, got->i32);
    TEST_ASSERT_EQUAL(want->s32, got->s32);
    TEST_ASSERT_TRUE(want->u64 == got->u64);
    TEST_ASSERT_TRUE(want->s64 == got->s64);
    TEST_ASSERT_EQUAL(want->flag, got->flag);
    TEST_ASSERT_TRUE(want->f == got->f);
    TEST_ASSERT_TRUE(want->d == got->d);
    TEST_ASSERT_EQUAL_STRING(want->text, got->text);
    TEST_ASSERT_EQUAL(want->data.size, got->data.size);
    TEST_ASSERT_EQUAL_MEMORY(want->data.bytes, got->data.bytes, want->data.size);
    TEST_ASSERT_EQUAL(want->color, got->color);
    TEST_ASSERT_EQUAL(want->numbers_count, got->numbers_count);
    TEST_ASSERT_EQUAL_INT32_ARRAY(want->numbers, got->numbers, want->numbers_count);
    TEST_ASSERT_EQUAL(want->has_inner, got->has_inner);
    TEST_ASSERT_EQUAL(want->inner.a, got->inner.a);
    TEST_ASSERT_EQUAL_STRING(want->inner.b, got->inner.b);
    TEST_ASSERT_EQUAL_HEX32(want->fx, got->fx);
}

/* Call Echo with a full message and check that the same comes back. */
static void echo(grpc_channel_t *ch, int seed)
{
    kittest_Sample request, reply;
    grpc_status_t status;
    fill_sample(&request, seed);
    bool ok = grpc_call(ch, "/kittest.Tester/Echo", kittest_Sample_fields, &request,
                        kittest_Sample_fields, &reply, &status);
    TEST_ASSERT_TRUE_MESSAGE(ok, net_last_error());
    TEST_ASSERT_EQUAL(GRPC_OK, status.code);
    TEST_ASSERT_EQUAL_STRING("", status.message);
    check_sample(&request, &reply);
}

/* ---- Calls that succeed ------------------------------------------------- */

TEST_CASE("live: grpc call without TLS, every kind of field", "[live]")
{
    grpc_channel_t *ch = open_channel("http", LIVE_GRPC_PLAIN, 5000);
    echo(ch, 0);
    grpc_close(ch);
}

TEST_CASE("live: grpc call over TLS", "[live]")
{
    live_need_tls();
    grpc_channel_t *ch = open_channel("https", LIVE_GRPC, 10000);
    echo(ch, 0);
    grpc_close(ch);
    TEST_ASSERT_EQUAL(0, net_tls_open_count());
}

TEST_CASE("live: grpc several calls on one channel, and an empty message", "[live]")
{
    grpc_channel_t *ch = open_channel("http", LIVE_GRPC_PLAIN, 5000);
    for (int i = 1; i <= 5; i++) {
        echo(ch, i);
    }
    /* A message whose fields all have their default value is zero bytes long. */
    kittest_Sample request = kittest_Sample_init_zero, reply;
    grpc_status_t status;
    fill_sample(&reply, 1);
    TEST_ASSERT_TRUE_MESSAGE(grpc_call(ch, "/kittest.Tester/Echo", kittest_Sample_fields, &request,
                                       kittest_Sample_fields, &reply, &status), net_last_error());
    TEST_ASSERT_EQUAL(0, reply.i32);
    TEST_ASSERT_EQUAL_STRING("", reply.text);
    TEST_ASSERT_EQUAL(0, reply.numbers_count);
    TEST_ASSERT_FALSE(reply.has_inner);
    grpc_close(ch);
}

TEST_CASE("live: grpc 2 KB of bytes each way", "[live]")
{
    enum { SIZE = 2000 };
    kittest_BlobRequest *request = calloc(1, sizeof(*request));
    kittest_BlobReply *reply = calloc(1, sizeof(*reply));
    TEST_ASSERT_NOT_NULL(request);
    TEST_ASSERT_NOT_NULL(reply);
    unsigned sum = 0;
    request->size = SIZE;
    request->data.size = SIZE;
    for (size_t i = 0; i < SIZE; i++) {
        request->data.bytes[i] = (uint8_t)(i * 3);
        sum += request->data.bytes[i];
    }
    grpc_channel_t *ch = open_channel("http", LIVE_GRPC_PLAIN, 5000);
    grpc_status_t status;
    bool ok = grpc_call(ch, "/kittest.Tester/Blob", kittest_BlobRequest_fields, request,
                        kittest_BlobReply_fields, reply, &status);
    bool same = ok && reply->data.size == SIZE;
    for (size_t i = 0; same && i < SIZE; i++) {
        same = reply->data.bytes[i] == live_pattern(i);
    }
    unsigned received = reply->received, reply_sum = reply->sum;

    /* A reply larger than the field it goes into (kit_test.options allows
     * 2048 bytes) fails the call, and only that call. */
    request->size = 3000;
    request->data.size = 0;
    grpc_status_t too_large;
    bool fits = grpc_call(ch, "/kittest.Tester/Blob", kittest_BlobRequest_fields, request,
                          kittest_BlobReply_fields, reply, &too_large);
    request->size = 10;
    grpc_status_t after;
    bool again = grpc_call(ch, "/kittest.Tester/Blob", kittest_BlobRequest_fields, request,
                           kittest_BlobReply_fields, reply, &after);
    unsigned after_size = reply->data.size;
    grpc_close(ch);
    free(request);
    free(reply);

    TEST_ASSERT_TRUE_MESSAGE(ok, status.message);
    TEST_ASSERT_TRUE_MESSAGE(same, "the bytes from the server changed on the way");
    TEST_ASSERT_EQUAL(SIZE, received);
    TEST_ASSERT_EQUAL(sum, reply_sum);
    TEST_ASSERT_FALSE(fits);
    TEST_ASSERT_EQUAL(GRPC_INTERNAL, too_large.code);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(too_large.message, "could not be decoded"), too_large.message);
    TEST_ASSERT_TRUE_MESSAGE(again, after.message);
    TEST_ASSERT_EQUAL(10, after_size);
}

TEST_CASE("live: grpc metadata reaches the server", "[live]")
{
    grpc_channel_t *ch = open_channel("http", LIVE_GRPC_PLAIN, 5000);
    kittest_MetaRequest request = { .name = "x-kit" };
    kittest_MetaReply reply;
    grpc_status_t status;
    const grpc_metadata_t metadata[] = { { "x-kit", "hello meta" }, { "authorization", "Bearer abc" } };
    TEST_ASSERT_TRUE(grpc_set_metadata(ch, metadata, 2));
    TEST_ASSERT_TRUE_MESSAGE(grpc_call(ch, "/kittest.Tester/Meta", kittest_MetaRequest_fields, &request,
                                       kittest_MetaReply_fields, &reply, &status), net_last_error());
    TEST_ASSERT_EQUAL_STRING("hello meta", reply.value);
    strcpy(request.name, "authorization");
    TEST_ASSERT_TRUE_MESSAGE(grpc_call(ch, "/kittest.Tester/Meta", kittest_MetaRequest_fields, &request,
                                       kittest_MetaReply_fields, &reply, &status), net_last_error());
    TEST_ASSERT_EQUAL_STRING("Bearer abc", reply.value);
    /* What the client itself sends with every call. */
    strcpy(request.name, "user-agent");
    TEST_ASSERT_TRUE(grpc_call(ch, "/kittest.Tester/Meta", kittest_MetaRequest_fields, &request,
                               kittest_MetaReply_fields, &reply, &status));
    TEST_ASSERT_EQUAL_STRING_LEN("grpc-c-esp32-netkit/", reply.value, 20);

    TEST_ASSERT_TRUE(grpc_set_metadata(ch, NULL, 0));
    strcpy(request.name, "x-kit");
    TEST_ASSERT_TRUE(grpc_call(ch, "/kittest.Tester/Meta", kittest_MetaRequest_fields, &request,
                               kittest_MetaReply_fields, &reply, &status));
    TEST_ASSERT_EQUAL_STRING("", reply.value);
    TEST_ASSERT_FALSE(grpc_set_metadata(ch, metadata, GRPC_MAX_METADATA + 1));
    grpc_close(ch);
}

/* ---- Calls that fail ---------------------------------------------------- */

TEST_CASE("live: grpc status and message of a failed call", "[live]")
{
    grpc_channel_t *ch = open_channel("http", LIVE_GRPC_PLAIN, 5000);
    kittest_Sample reply;
    grpc_status_t status;

    /* The message travels percent-encoded: "%" and what is not ASCII must
     * come out as they went in ("caf" + e with an accent, in UTF-8). */
    kittest_FailRequest request = { .code = GRPC_NOT_FOUND, .message = "no such thing: 100% gone, caf\xc3\xa9" };
    TEST_ASSERT_FALSE(grpc_call(ch, "/kittest.Tester/Fail", kittest_FailRequest_fields, &request,
                                kittest_Sample_fields, &reply, &status));
    TEST_ASSERT_EQUAL(GRPC_NOT_FOUND, status.code);
    TEST_ASSERT_EQUAL_STRING("no such thing: 100% gone, caf\xc3\xa9", status.message);
    TEST_ASSERT_EQUAL_STRING("NOT_FOUND", grpc_status_name(status.code));
    TEST_ASSERT_EQUAL_STRING("gRPC status 5: no such thing: 100% gone, caf\xc3\xa9", net_last_error());

    request = (kittest_FailRequest){ .code = GRPC_PERMISSION_DENIED, .message = "not for you" };
    TEST_ASSERT_FALSE(grpc_call(ch, "/kittest.Tester/Fail", kittest_FailRequest_fields, &request,
                                kittest_Sample_fields, &reply, NULL));     /* no status wanted */
    TEST_ASSERT_EQUAL_STRING("gRPC status 7: not for you", net_last_error());

    /* A method the server does not have. */
    TEST_ASSERT_FALSE(grpc_call(ch, "/kittest.Tester/Nope", kittest_FailRequest_fields, &request,
                                kittest_Sample_fields, &reply, &status));
    TEST_ASSERT_EQUAL(GRPC_UNIMPLEMENTED, status.code);
    printf("unknown method: %s\n", status.message);

    /* Failed calls leave the channel in order. */
    echo(ch, 7);
    grpc_close(ch);
}

TEST_CASE("live: grpc gives up at the deadline and the channel stays usable", "[live]")
{
    grpc_channel_t *ch = open_channel("http", LIVE_GRPC_PLAIN, 1000);
    kittest_SlowRequest request = { .delay_ms = 3000 };
    kittest_Sample reply;
    grpc_status_t status;
    uint64_t start = osal_time_ms();
    TEST_ASSERT_FALSE(grpc_call(ch, "/kittest.Tester/Slow", kittest_SlowRequest_fields, &request,
                                kittest_Sample_fields, &reply, &status));
    unsigned ms = (unsigned)(osal_time_ms() - start);
    printf("deadline: %s after %u ms\n", status.message, ms);
    TEST_ASSERT_EQUAL(GRPC_DEADLINE_EXCEEDED, status.code);
    TEST_ASSERT_UINT32_WITHIN(400, 1000, ms);

    request.delay_ms = 100;
    TEST_ASSERT_TRUE_MESSAGE(grpc_call(ch, "/kittest.Tester/Slow", kittest_SlowRequest_fields, &request,
                                       kittest_Sample_fields, &reply, &status), net_last_error());
    TEST_ASSERT_EQUAL_STRING("slow reply", reply.text);
    grpc_close(ch);
}

TEST_CASE("live: grpc against servers that are not gRPC", "[live]")
{
    char url[96];
    kittest_Sample request = kittest_Sample_init_zero, reply;
    grpc_status_t status;

    /* HTTP/2, but a web server: it answers 404 in plain text. */
    grpc_channel_t *ch = open_channel("http", LIVE_H2_PLAIN, 5000);
    TEST_ASSERT_FALSE(grpc_call(ch, "/kittest.Tester/Echo", kittest_Sample_fields, &request,
                                kittest_Sample_fields, &reply, &status));
    TEST_ASSERT_EQUAL(GRPC_UNIMPLEMENTED, status.code);
    TEST_ASSERT_EQUAL_STRING("the server did not answer in gRPC (HTTP status 404)", status.message);
    grpc_close(ch);

    /* Not HTTP/2 at all. */
    live_url(url, sizeof(url), "http", LIVE_HTTP, "");
    TEST_ASSERT_NULL(grpc_open(url, 5000));
    TEST_ASSERT_EQUAL_STRING("the server does not speak HTTP/2 on this port", net_last_error());

    /* Nothing listens here. */
    live_url(url, sizeof(url), "http", LIVE_ECHO + 3, "");
    TEST_ASSERT_NULL(grpc_open(url, 5000));
    TEST_ASSERT_EQUAL_STRING("connection refused", net_last_error());

    /* Arguments that cannot work are refused before anything is sent. */
    ch = open_channel("http", LIVE_GRPC_PLAIN, 5000);
    TEST_ASSERT_FALSE(grpc_call(ch, "kittest.Tester/Echo", kittest_Sample_fields, &request,
                                kittest_Sample_fields, &reply, &status));
    TEST_ASSERT_EQUAL(GRPC_INTERNAL, status.code);
    TEST_ASSERT_EQUAL_STRING("bad argument", status.message);
    grpc_close(ch);
}

/* ---- Cost -------------------------------------------------------------- */

TEST_CASE("live: grpc call time and memory", "[live]")
{
    enum { CALLS = 20 };
    live_need_tls();
    /* Once before measuring, so that what is set up at first use is not counted. */
    grpc_channel_t *ch = open_channel("https", LIVE_GRPC, 10000);
    grpc_close(ch);
    osal_sleep_ms(300);

    size_t before = heap_caps_get_free_size(MALLOC_CAP_8BIT);
    uint64_t start = osal_time_ms();
    ch = open_channel("https", LIVE_GRPC, 10000);
    unsigned open_ms = (unsigned)(osal_time_ms() - start);
    size_t open = heap_caps_get_free_size(MALLOC_CAP_8BIT);

    start = osal_time_ms();
    for (int i = 0; i < CALLS; i++) {
        echo(ch, i);
    }
    unsigned calls_ms = (unsigned)(osal_time_ms() - start);
    size_t low = heap_caps_get_minimum_free_size(MALLOC_CAP_8BIT);
    grpc_close(ch);
    osal_sleep_ms(300);
    size_t after = heap_caps_get_free_size(MALLOC_CAP_8BIT);

    printf("gRPC channel over TLS: open %u ms, %u bytes of heap; %d calls in %u ms (%u ms each)\n"
           "  heap free: %u before, %u after closing, lowest since boot %u\n",
           open_ms, (unsigned)(before - open), CALLS, calls_ms, calls_ms / CALLS,
           (unsigned)before, (unsigned)after, (unsigned)low);
    TEST_ASSERT_EQUAL(0, net_tls_open_count());
    TEST_ASSERT_GREATER_THAN_MESSAGE(before, after + 2048, "memory was not given back");
}

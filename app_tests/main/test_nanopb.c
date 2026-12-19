/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/* On-device tests for protobuf messages: nanopb, and the build step that
 * turns a .proto file into C (kit_proto() in CMakeLists.txt). The message
 * is kittest.Sample from ../integration/main/kit_test.proto, which has one
 * field of every kind. No network is used.
 *
 * The byte arrays below were made on the computer with Google's protobuf
 * library from the same .proto file, so they show that the board's bytes
 * are the ones every other protobuf program reads and writes. */

#include <stdio.h>
#include <string.h>

#include <pb_decode.h>
#include <pb_encode.h>

#include "kit_test.pb.h"
#include "unity.h"

/* i32 -5, s32 -7, u64 2^40, s64 -2^40, flag, f 1.5, d 2.25, text "text number 0",
 * data 00 01 ff, color BLUE, numbers 1 -2 3, inner { a 9, b "in" }, fx 0xdeadbeef. */
static const uint8_t FULL[] = {
    0x08, 0xfb, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x01, 0x10, 0x0d, 0x18, 0x80, 0x80,
    0x80, 0x80, 0x80, 0x20, 0x20, 0xff, 0xff, 0xff, 0xff, 0xff, 0x3f, 0x28, 0x01, 0x35, 0x00, 0x00,
    0xc0, 0x3f, 0x39, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x40, 0x42, 0x0d, 0x74, 0x65, 0x78,
    0x74, 0x20, 0x6e, 0x75, 0x6d, 0x62, 0x65, 0x72, 0x20, 0x30, 0x4a, 0x03, 0x00, 0x01, 0xff, 0x50,
    0x02, 0x5a, 0x0c, 0x01, 0xfe, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x01, 0x03, 0x62,
    0x06, 0x08, 0x09, 0x12, 0x02, 0x69, 0x6e, 0x6d, 0xef, 0xbe, 0xad, 0xde,
};

static void fill(kittest_Sample *s)
{
    *s = (kittest_Sample)kittest_Sample_init_zero;
    s->i32 = -5;
    s->s32 = -7;
    s->u64 = 1ULL << 40;
    s->s64 = -(1LL << 40);
    s->flag = true;
    s->f = 1.5f;
    s->d = 2.25;
    strcpy(s->text, "text number 0");
    s->data.size = 3;
    memcpy(s->data.bytes, "\x00\x01\xff", 3);
    s->color = kittest_Color_BLUE;
    s->numbers_count = 3;
    s->numbers[0] = 1;
    s->numbers[1] = -2;
    s->numbers[2] = 3;
    s->has_inner = true;
    s->inner.a = 9;
    strcpy(s->inner.b, "in");
    s->fx = 0xdeadbeef;
}

static void check(const kittest_Sample *got)
{
    kittest_Sample want;
    fill(&want);
    TEST_ASSERT_EQUAL(want.i32, got->i32);
    TEST_ASSERT_EQUAL(want.s32, got->s32);
    TEST_ASSERT_TRUE(want.u64 == got->u64);
    TEST_ASSERT_TRUE(want.s64 == got->s64);
    TEST_ASSERT_TRUE(got->flag);
    TEST_ASSERT_TRUE(want.f == got->f);
    TEST_ASSERT_TRUE(want.d == got->d);
    TEST_ASSERT_EQUAL_STRING(want.text, got->text);
    TEST_ASSERT_EQUAL(3, got->data.size);
    TEST_ASSERT_EQUAL_MEMORY(want.data.bytes, got->data.bytes, 3);
    TEST_ASSERT_EQUAL(kittest_Color_BLUE, got->color);
    TEST_ASSERT_EQUAL(3, got->numbers_count);
    TEST_ASSERT_EQUAL_INT32_ARRAY(want.numbers, got->numbers, 3);
    TEST_ASSERT_TRUE(got->has_inner);
    TEST_ASSERT_EQUAL(9, got->inner.a);
    TEST_ASSERT_EQUAL_STRING("in", got->inner.b);
    TEST_ASSERT_EQUAL_HEX32(0xdeadbeef, got->fx);
}

TEST_CASE("protobuf: encoding gives the bytes other protobuf programs give", "[nanopb]")
{
    uint8_t buf[kittest_Sample_size];
    kittest_Sample s;
    fill(&s);
    pb_ostream_t out = pb_ostream_from_buffer(buf, sizeof(buf));
    TEST_ASSERT_TRUE_MESSAGE(pb_encode(&out, kittest_Sample_fields, &s), PB_GET_ERROR(&out));
    TEST_ASSERT_EQUAL(sizeof(FULL), out.bytes_written);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(FULL, buf, sizeof(FULL));

    /* The size can be asked for without encoding. */
    size_t size = 0;
    TEST_ASSERT_TRUE(pb_get_encoded_size(&size, kittest_Sample_fields, &s));
    TEST_ASSERT_EQUAL(sizeof(FULL), size);

    /* A message with nothing set is no bytes at all. */
    s = (kittest_Sample)kittest_Sample_init_zero;
    out = pb_ostream_from_buffer(buf, sizeof(buf));
    TEST_ASSERT_TRUE(pb_encode(&out, kittest_Sample_fields, &s));
    TEST_ASSERT_EQUAL(0, out.bytes_written);
}

TEST_CASE("protobuf: decoding bytes from another protobuf program", "[nanopb]")
{
    kittest_Sample s;
    memset(&s, 0xa5, sizeof(s));        /* decoding must not depend on what was there */
    pb_istream_t in = pb_istream_from_buffer(FULL, sizeof(FULL));
    TEST_ASSERT_TRUE_MESSAGE(pb_decode(&in, kittest_Sample_fields, &s), PB_GET_ERROR(&in));
    check(&s);

    /* No bytes: every field has its default value. */
    memset(&s, 0xa5, sizeof(s));
    in = pb_istream_from_buffer(FULL, 0);
    TEST_ASSERT_TRUE(pb_decode(&in, kittest_Sample_fields, &s));
    TEST_ASSERT_EQUAL(0, s.i32);
    TEST_ASSERT_EQUAL_STRING("", s.text);
    TEST_ASSERT_EQUAL(0, s.numbers_count);
    TEST_ASSERT_FALSE(s.has_inner);
}

TEST_CASE("protobuf: fields this program does not know are skipped", "[nanopb]")
{
    /* i32 = 7, then fields 99 (a number), 100 (a text) and 101 (4 bytes),
     * as a newer version of the message might send them. */
    static const uint8_t newer[] = {
        0x08, 0x07, 0x98, 0x06, 0x05, 0xa2, 0x06, 0x03, 0x61, 0x62, 0x63, 0xad, 0x06, 0x01, 0x02, 0x03, 0x04,
    };
    kittest_Sample s;
    pb_istream_t in = pb_istream_from_buffer(newer, sizeof(newer));
    TEST_ASSERT_TRUE_MESSAGE(pb_decode(&in, kittest_Sample_fields, &s), PB_GET_ERROR(&in));
    TEST_ASSERT_EQUAL(7, s.i32);
    TEST_ASSERT_EQUAL_STRING("", s.text);
}

TEST_CASE("protobuf: what does not fit its field is refused, not cut", "[nanopb]")
{
    uint8_t bytes[2 + 48];
    kittest_Sample s;

    /* text is char[48] (kit_test.options): 47 characters fit, 48 do not. */
    bytes[0] = 0x42;                    /* field 8, a text follows */
    bytes[1] = 47;
    memset(bytes + 2, 'y', 48);
    pb_istream_t in = pb_istream_from_buffer(bytes, 2 + 47);
    TEST_ASSERT_TRUE_MESSAGE(pb_decode(&in, kittest_Sample_fields, &s), PB_GET_ERROR(&in));
    TEST_ASSERT_EQUAL(47, strlen(s.text));
    bytes[1] = 48;
    in = pb_istream_from_buffer(bytes, 2 + 48);
    TEST_ASSERT_FALSE(pb_decode(&in, kittest_Sample_fields, &s));
    printf("text too long: %s\n", PB_GET_ERROR(&in));

    /* numbers holds 8 (kit_test.options): 9 are one too many. */
    static const uint8_t nine[] = { 0x5a, 0x09, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09 };
    in = pb_istream_from_buffer(nine, sizeof(nine));
    TEST_ASSERT_FALSE(pb_decode(&in, kittest_Sample_fields, &s));
    printf("too many numbers: %s\n", PB_GET_ERROR(&in));

    /* A message cut off in the middle. */
    in = pb_istream_from_buffer(FULL, sizeof(FULL) - 3);
    TEST_ASSERT_FALSE(pb_decode(&in, kittest_Sample_fields, &s));
    printf("cut off: %s\n", PB_GET_ERROR(&in));

    /* Encoding into too small a buffer fails as well. */
    fill(&s);
    pb_ostream_t out = pb_ostream_from_buffer(bytes, sizeof(bytes));
    TEST_ASSERT_FALSE(pb_encode(&out, kittest_Sample_fields, &s));
    printf("buffer too small: %s\n", PB_GET_ERROR(&out));
}

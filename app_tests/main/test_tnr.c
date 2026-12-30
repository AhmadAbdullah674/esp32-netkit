/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/* On-device tests for components/tnr. They need no camera: the pictures
 * are made here, a still scene with noise of about the size an OV2640
 * showed in room light (1.2 counts in Y, 2 in U and V). */

#include <string.h>

#include "tnr.h"
#include "unity.h"

#define W 32
#define H 24
#define N (W * H * 2)

static uint8_t s_last[N], s_last2[N], s_scene[N], s_pic[N], s_pic2[N];
static uint32_t s_seed;

static unsigned rnd(unsigned below)
{
    s_seed = s_seed * 1103515245u + 12345u;
    return (s_seed >> 16) % below;
}

/* A scene with a slope, an edge and a thin line in Y, and slopes in U and V. */
static void make_scene(void)
{
    for (int y = 0; y < H; y++) {
        for (int x = 0; x < W; x += 2) {
            uint8_t *p = &s_scene[(y * W + x) * 2];
            int level = 60 + 3 * x + (y >= 6 && y < 12 && x >= 8 && x < 16 ? 70 : 0);
            p[0] = p[2] = (uint8_t)(y == 18 ? 30 : level);
            p[1] = (uint8_t)(118 + x / 2);
            p[3] = (uint8_t)(140 - y / 2);
        }
    }
}

/* The scene as a sensor would deliver it: each byte with its own noise,
 * and 0.3 above the scene on average, so that a filter that rounds badly
 * shows. */
static void take_picture(uint8_t *pic)
{
    for (int i = 0; i < N; i++) {
        int noise = (i & 1) ? (int)(rnd(5) + rnd(5)) - 4 : (int)(rnd(3) + rnd(3)) - 2;
        pic[i] = (uint8_t)(s_scene[i] + noise + (rnd(10) < 3 ? 1 : 0));
    }
}

static void feed(tnr_t *t, uint8_t *pic, size_t piece)
{
    tnr_begin(t);
    for (size_t at = 0; at < N; at += piece) {
        tnr_feed(t, pic + at, at + piece <= N ? piece : N - at);
    }
}

TEST_CASE("tnr: the first picture passes as it is, and so does one after a restart", "[tnr]")
{
    tnr_t t;
    s_seed = 1;
    make_scene();
    tnr_init(&t, s_last, W, H);
    take_picture(s_pic);
    memcpy(s_pic2, s_pic, N);
    feed(&t, s_pic, 64);
    TEST_ASSERT_EQUAL_MEMORY(s_pic2, s_pic, N);

    take_picture(s_pic);
    memcpy(s_pic2, s_pic, N);
    feed(&t, s_pic, 64);
    TEST_ASSERT_TRUE(memcmp(s_pic2, s_pic, N) != 0);    /* the second one is filtered */

    tnr_restart(&t);
    take_picture(s_pic);
    memcpy(s_pic2, s_pic, N);
    feed(&t, s_pic, 64);
    TEST_ASSERT_EQUAL_MEMORY(s_pic2, s_pic, N);
}

TEST_CASE("tnr: a first picture that was not complete is not used to filter the next", "[tnr]")
{
    tnr_t t;
    s_seed = 2;
    make_scene();
    tnr_init(&t, s_last, W, H);
    take_picture(s_pic);
    tnr_begin(&t);
    tnr_feed(&t, s_pic, N / 2);                 /* only the top half arrives */
    take_picture(s_pic);
    memcpy(s_pic2, s_pic, N);
    feed(&t, s_pic, 64);
    TEST_ASSERT_EQUAL_MEMORY(s_pic2, s_pic, N);
}

TEST_CASE("tnr: every result lies between the new and the old value, and four pictures lose nothing", "[tnr]")
{
    for (int colour = 0; colour < 2; colour++) {
        for (int now = 0; now < 256; now++) {
            for (int last = 0; last < 256; last++) {
                int low = now < last ? now : last, high = now < last ? last : now, sum = 0;
                for (unsigned round = 0; round < 4; round++) {
                    int out = tnr_mix((uint8_t)now, (uint8_t)last, colour != 0, round);
                    if (out < low || out > high) {
                        TEST_FAIL_MESSAGE("a result outside the two values");
                    }
                    sum += out - now;
                }
                /* The four ways to round add up to a whole number of
                 * quarters of the difference: 0 to 3 of them. */
                int d = last - now;
                if (d != 0 && (sum % d != 0 || sum / d < 0 || sum / d > 3)) {
                    TEST_FAIL_MESSAGE("the four ways to round do not add up");
                }
            }
        }
    }
    /* A difference of 2 in Y is halved, in U and V three quarters are kept. */
    TEST_ASSERT_EQUAL(101, tnr_mix(100, 102, false, 0));
    TEST_ASSERT_EQUAL(103, tnr_mix(100, 104, true, 0));
    /* A real change passes untouched: 9 in Y, 12 in U and V. */
    TEST_ASSERT_EQUAL(100, tnr_mix(100, 109, false, 3));
    TEST_ASSERT_EQUAL(100, tnr_mix(100, 88, true, 3));
}

TEST_CASE("tnr: the same bytes come out whatever the size of the pieces", "[tnr]")
{
    static const size_t PIECE[] = { 4, 36, 2048, 6, 7, 1 };
    tnr_t whole, pieces;
    s_seed = 3;
    make_scene();
    tnr_init(&whole, s_last, W, H);
    for (int i = 0; i < 6; i++) {
        tnr_init(&pieces, s_last2, W, H);
        tnr_init(&whole, s_last, W, H);
        s_seed = 30;
        for (int picture = 0; picture < 6; picture++) {
            take_picture(s_pic);
            memcpy(s_pic2, s_pic, N);
            feed(&whole, s_pic, N);
            feed(&pieces, s_pic2, PIECE[i]);
            TEST_ASSERT_EQUAL_MEMORY(s_pic, s_pic2, N);
        }
    }
}

TEST_CASE("tnr: a picture that is read again comes out the same", "[tnr]")
{
    tnr_t once, twice;
    s_seed = 4;
    make_scene();
    tnr_init(&once, s_last, W, H);
    tnr_init(&twice, s_last2, W, H);
    for (int picture = 0; picture < 4; picture++) {
        static uint8_t raw[N];
        take_picture(raw);
        memcpy(s_pic, raw, N);
        feed(&once, s_pic, 64);

        /* Half of it, then from the start again, as the camera would
         * deliver its stored bytes a second time. */
        tnr_begin(&twice);
        memcpy(s_pic2, raw, N);
        tnr_feed(&twice, s_pic2, N / 2);
        TEST_ASSERT_EQUAL_MEMORY(s_pic, s_pic2, N / 2);
        tnr_rewind(&twice);
        memcpy(s_pic2, raw, N);
        for (size_t at = 0; at < N; at += 100) {
            tnr_feed(&twice, s_pic2 + at, at + 100 <= N ? 100 : N - at);
        }
        TEST_ASSERT_EQUAL_MEMORY(s_pic, s_pic2, N);
        /* And a third time, after all of it was read. */
        tnr_rewind(&twice);
        memcpy(s_pic2, raw, N);
        tnr_feed(&twice, s_pic2, N);
        TEST_ASSERT_EQUAL_MEMORY(s_pic, s_pic2, N);
    }
}

TEST_CASE("tnr: bytes after the picture's end are left alone", "[tnr]")
{
    static uint8_t more[N + 8];
    tnr_t t;
    s_seed = 5;
    make_scene();
    tnr_init(&t, s_last, W, H);
    for (int picture = 0; picture < 3; picture++) {
        take_picture(more);
        memset(more + N, 0xA5, 8);
        tnr_begin(&t);
        tnr_feed(&t, more, N + 8);
        tnr_feed(&t, more + N, 8);
        for (int i = 0; i < 8; i++) {
            TEST_ASSERT_EQUAL_HEX8(0xA5, more[N + i]);
        }
    }
}

TEST_CASE("tnr: a still scene has less noise afterwards, and the same mean", "[tnr]")
{
    static uint32_t in1[N], in2[N], out1[N], out2[N];
    enum { PICTURES = 200 };
    tnr_t t;
    s_seed = 6;
    make_scene();
    tnr_init(&t, s_last, W, H);
    memset(in1, 0, sizeof(in1));
    memset(in2, 0, sizeof(in2));
    memset(out1, 0, sizeof(out1));
    memset(out2, 0, sizeof(out2));
    for (int picture = 0; picture < 20 + PICTURES; picture++) {
        take_picture(s_pic);
        memcpy(s_pic2, s_pic, N);
        feed(&t, s_pic, 2048);
        if (picture < 20) {
            continue;
        }
        for (int i = 0; i < N; i++) {
            in1[i] += s_pic2[i];
            in2[i] += (uint32_t)s_pic2[i] * s_pic2[i];
            out1[i] += s_pic[i];
            out2[i] += (uint32_t)s_pic[i] * s_pic[i];
        }
    }
    /* For Y (even bytes) and for U and V (odd): the spread of one byte
     * over the pictures, summed over the bytes, and the sum of all bytes. */
    for (int colour = 0; colour < 2; colour++) {
        int64_t var_in = 0, var_out = 0, sum_in = 0, sum_out = 0;
        for (int i = colour; i < N; i += 2) {
            var_in += (int64_t)PICTURES * in2[i] - (int64_t)in1[i] * in1[i];
            var_out += (int64_t)PICTURES * out2[i] - (int64_t)out1[i] * out1[i];
            sum_in += in1[i];
            sum_out += out1[i];
        }
        /* The variance falls to under 55 % in Y and under 30 % in U and V
         * (a computer gave 44 % and 20 %). */
        TEST_ASSERT_TRUE(var_out * 100 < var_in * (colour ? 30 : 55));
        /* The mean moves by less than 0.03 counts. */
        int64_t moved = sum_out > sum_in ? sum_out - sum_in : sum_in - sum_out;
        TEST_ASSERT_TRUE(moved * 100 < (int64_t)3 * PICTURES * (N / 2));
    }
}

TEST_CASE("tnr: a small step is followed to the end, a large one passes at once", "[tnr]")
{
    static const int STEP[] = { 1, 2, -1, -3, 5 };
    tnr_t t;
    for (int s = 0; s < 5; s++) {
        tnr_init(&t, s_last, W, H);
        memset(s_pic, 100, N);
        feed(&t, s_pic, 64);
        feed(&t, s_pic, 64);
        /* No noise at all: nothing but the rounding can carry the level over. */
        for (int picture = 0; picture < 24; picture++) {
            memset(s_pic, 100 + STEP[s], N);
            feed(&t, s_pic, 64);
        }
        for (int i = 0; i < N; i++) {
            TEST_ASSERT_EQUAL(100 + STEP[s], s_pic[i]);
        }
    }
    memset(s_pic, 130, N);
    feed(&t, s_pic, 64);
    for (int i = 0; i < N; i++) {
        TEST_ASSERT_EQUAL(130, s_pic[i]);
    }
}

TEST_CASE("tnr: something that moved leaves a short trail only", "[tnr]")
{
    tnr_t t;
    s_seed = 7;
    tnr_init(&t, s_last, W, H);
    /* A patch 6 counts brighter than a flat grey for ten pictures, then gone. */
    for (int picture = 0; picture < 20; picture++) {
        int sum = 0;
        for (int i = 0; i < N; i++) {
            bool patch = picture < 10 && !(i & 1) && i >= N / 4 && i < N / 2;
            s_pic[i] = (uint8_t)((i & 1 ? 128 : 100) + (patch ? 6 : 0) + (int)rnd(3) - 1);
        }
        feed(&t, s_pic, 64);
        for (int i = N / 4; i < N / 2; i += 2) {
            sum += s_pic[i] - 100;
        }
        int trail_x100 = sum * 100 / (N / 8);
        if (picture == 10) {
            TEST_ASSERT_TRUE(trail_x100 < 350);         /* the first picture without it */
        }
        if (picture >= 14) {
            TEST_ASSERT_INT_WITHIN(40, 0, trail_x100);  /* four pictures later */
        }
    }
}

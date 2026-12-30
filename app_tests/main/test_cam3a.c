/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/* On-device tests for components/cam3a. They need no camera: the pictures
 * are made here, from a model of how a sensor's colours follow its gains
 * that was measured on an OV2640 (tools/cam_lab.py, December 2026): the
 * mean U of a white wall moved by about 95 counts and its mean V by about
 * 58 for a gain e times as large. */

#include <string.h>

#include "cam3a.h"
#include "unity.h"

#define W 160
#define H 120

/* The gains at which the model's white surfaces have no colour. */
#define TRUE_R 0x3D
#define TRUE_B 0x56

static uint8_t s_row[W * 2];
static uint32_t s_seed;

static int noise(void)
{
    s_seed = s_seed * 1103515245u + 12345u;
    return (int)((s_seed >> 16) % 5) - 2;       /* -2 .. 2 */
}

static uint8_t clip(int v)
{
    return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
}

/* Per cent of each row that is pale and warm, like plywood, taken from
 * the red box's share. */
static int s_plywood;

/* One picture as the sensor would deliver it with the gains g, fed in
 * pieces of `piece` bytes. white: per cent of each row that is a white
 * wall; the rest is a red box, and the lowest fifth of the picture dark. */
static void feed_picture(cam3a_t *wb, const cam3a_gains_t *g, int true_r, int true_b, int white, int piece)
{
    int du = 95 * ((int)g->b - true_b) / true_b;
    int dv = 58 * ((int)g->r - true_r) / true_r;
    cam3a_begin(wb, W, H);
    for (int y = 0; y < H; y++) {
        for (int x = 0; x < W; x += 2) {
            uint8_t *p = &s_row[x * 2];
            if (y >= H * 4 / 5) {                   /* dark */
                p[0] = p[2] = 30;
                p[1] = clip(128 + noise());
                p[3] = clip(128 + noise());
            } else if (x * 100 < W * white) {       /* white wall */
                p[0] = p[2] = clip(170 + noise());
                p[1] = clip(128 + du + noise());
                p[3] = clip(128 + dv + noise());
            } else if (x * 100 < W * (white + s_plywood)) {    /* pale and warm */
                p[0] = p[2] = clip(150 + noise());
                p[1] = clip(128 - 8 + du + noise());
                p[3] = clip(128 + 6 + dv + noise());
            } else {                                /* red box */
                p[0] = p[2] = 90;
                p[1] = clip(128 - 20 + du / 2 + noise());
                p[3] = clip(128 + 45 + dv / 2 + noise());
            }
        }
        for (int at = 0; at < W * 2; at += piece) {
            cam3a_feed(wb, &s_row[at], (size_t)(at + piece <= W * 2 ? piece : W * 2 - at));
        }
    }
}

/* Run the loop for `pictures`, as a sensor that takes new gains at once.
 * Returns how often the gains changed. */
static int run(cam3a_t *wb, int true_r, int true_b, int white, int pictures)
{
    cam3a_gains_t g;
    int changes = 0;
    cam3a_get_gains(wb, &g);
    for (int i = 0; i < pictures; i++) {
        feed_picture(wb, &g, true_r, true_b, white, 64);
        changes += cam3a_end(wb, &g) ? 1 : 0;
    }
    return changes;
}

TEST_CASE("cam3a: the gains reach the white point from four far starts", "[cam3a]")
{
    static const cam3a_gains_t START[] = { { 0x40, 64, 0x40 }, { 0x42, 64, 0x71 }, { 0x5E, 64, 0x54 }, { 0x30, 64, 0x30 } };
    for (int s = 0; s < 4; s++) {
        cam3a_t wb;
        cam3a_gains_t g;
        s_seed = 1 + (uint32_t)s;
        cam3a_init(&wb, &START[s]);
        run(&wb, TRUE_R, TRUE_B, 60, 40);
        cam3a_get_gains(&wb, &g);
        TEST_ASSERT_INT_WITHIN(2, TRUE_R, g.r);
        TEST_ASSERT_INT_WITHIN(2, TRUE_B, g.b);
        TEST_ASSERT_EQUAL(64, g.g);
        TEST_ASSERT_EQUAL(CAM3A_TRACK, cam3a_state(&wb));
    }
}

TEST_CASE("cam3a: balanced gains stay, they do not hunt", "[cam3a]")
{
    cam3a_t wb;
    s_seed = 7;
    cam3a_init(&wb, NULL);
    run(&wb, TRUE_R, TRUE_B, 60, 30);
    TEST_ASSERT_EQUAL(CAM3A_TRACK, cam3a_state(&wb));
    /* Noise of 2 counts on every pixel must not move the gains. */
    TEST_ASSERT_EQUAL(0, run(&wb, TRUE_R, TRUE_B, 60, 200));
}

TEST_CASE("cam3a: a scene without white keeps the gains", "[cam3a]")
{
    cam3a_t wb;
    cam3a_gains_t before, after;
    s_seed = 11;
    cam3a_init(&wb, NULL);
    run(&wb, TRUE_R, TRUE_B, 60, 30);
    cam3a_get_gains(&wb, &before);
    /* Only the red box and the dark part are in view, for a long time. */
    TEST_ASSERT_EQUAL(0, run(&wb, TRUE_R, TRUE_B, 0, 300));
    cam3a_get_gains(&wb, &after);
    TEST_ASSERT_EQUAL(before.r, after.r);
    TEST_ASSERT_EQUAL(before.b, after.b);
    /* White comes back: tracking again, at the same gains. */
    run(&wb, TRUE_R, TRUE_B, 60, 10);
    TEST_ASSERT_EQUAL(CAM3A_TRACK, cam3a_state(&wb));
}

TEST_CASE("cam3a: another light is followed", "[cam3a]")
{
    cam3a_t wb;
    cam3a_gains_t g;
    s_seed = 13;
    cam3a_init(&wb, NULL);
    run(&wb, TRUE_R, TRUE_B, 60, 30);
    /* A cooler light: white now needs more red and less blue. */
    run(&wb, 0x4A, 0x48, 60, 80);
    cam3a_get_gains(&wb, &g);
    TEST_ASSERT_INT_WITHIN(2, 0x4A, g.r);
    TEST_ASSERT_INT_WITHIN(2, 0x48, g.b);
}

TEST_CASE("cam3a: a picture that is not complete changes nothing", "[cam3a]")
{
    cam3a_t wb;
    cam3a_gains_t g = { 0x40, 64, 0x40 }, out = { 1, 2, 3 };
    cam3a_init(&wb, &g);
    cam3a_begin(&wb, W, H);
    memset(s_row, 128, sizeof(s_row));
    cam3a_feed(&wb, s_row, sizeof(s_row));          /* one row of 120 */
    TEST_ASSERT_FALSE(cam3a_end(&wb, &out));
    TEST_ASSERT_EQUAL(1, out.r);
    /* And no picture at all. */
    TEST_ASSERT_FALSE(cam3a_end(&wb, &out));
    cam3a_get_gains(&wb, &out);
    TEST_ASSERT_EQUAL(0x40, out.r);
    TEST_ASSERT_EQUAL(0x40, out.b);
}

TEST_CASE("cam3a: the same pixels are looked at whatever the size of the pieces", "[cam3a]")
{
    static const int PIECE[] = { 4, 36, 64, 320 };
    cam3a_stats_t first = { 0 }, st;
    for (int i = 0; i < 4; i++) {
        cam3a_t wb;
        cam3a_gains_t g = { 0x40, 64, 0x40 }, out;
        s_seed = 99;
        cam3a_init(&wb, &g);
        feed_picture(&wb, &g, TRUE_R, TRUE_B, 60, PIECE[i]);
        cam3a_end(&wb, &out);
        cam3a_get_stats(&wb, &st);
        if (i == 0) {
            first = st;
            TEST_ASSERT_EQUAL(600, st.seen);
        }
        TEST_ASSERT_EQUAL(first.seen, st.seen);
        TEST_ASSERT_EQUAL(first.neutral, st.neutral);
        TEST_ASSERT_EQUAL(first.du_x16, st.du_x16);
        TEST_ASSERT_EQUAL(first.dv_x16, st.dv_x16);
    }
}

TEST_CASE("cam3a: a pale warm surface beside the wall does not tint the wall", "[cam3a]")
{
    cam3a_t wb;
    cam3a_gains_t g;
    s_seed = 17;
    s_plywood = 25;                 /* the wall has 40 % of each row, plywood 25 % */
    cam3a_init(&wb, NULL);
    run(&wb, TRUE_R, TRUE_B, 40, 80);
    s_plywood = 0;
    cam3a_get_gains(&wb, &g);
    /* The mean of both would end 2 units of red below and 3 of blue above. */
    TEST_ASSERT_INT_WITHIN(1, TRUE_R, g.r);
    TEST_ASSERT_INT_WITHIN(1, TRUE_B, g.b);
}

TEST_CASE("cam3a: white can be asked to end up warm", "[cam3a]")
{
    cam3a_t wb;
    cam3a_gains_t g;
    s_seed = 19;
    cam3a_init(&wb, NULL);
    cam3a_set_target(&wb, -8, 6);
    run(&wb, TRUE_R, TRUE_B, 60, 80);
    cam3a_get_gains(&wb, &g);
    /* V 6 above needs red 6 / 58 higher, U 8 below needs blue 8 / 95 lower. */
    TEST_ASSERT_INT_WITHIN(2, TRUE_R + TRUE_R * 6 / 58, g.r);
    TEST_ASSERT_INT_WITHIN(2, TRUE_B - TRUE_B * 8 / 95, g.b);
}

TEST_CASE("cam3a: its state stays small", "[cam3a]")
{
    /* The header promises 80 bytes. */
    TEST_ASSERT_TRUE(sizeof(cam3a_t) <= 80);
}

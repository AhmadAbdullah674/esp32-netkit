/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/*
 * cam3a implementation. See cam3a.h.
 *
 * How it decides. A pixel counts as neutral if its brightness is from
 * Y_MIN to Y_MAX - 1 and |U - 128| + |V - 128| is within a limit. V rises
 * with red and U with blue, so the mean V - 128 of the neutral pixels says
 * how much red is too much, and the mean U - 128 the same for blue.
 *
 * Searching: the limit is wide, so that white surfaces count although the
 * gains are still far off, and each gain moves in proportion to its
 * error, by an eighth at most. Tracking: the limit is narrow, the error
 * is smoothed over pictures, and a gain moves by one unit (1.6 %) only
 * when the smoothed error is clear.
 *
 * While tracking, the error is not the mean of all neutral pixels but of
 * those within CORE of the most common pale colour, which is followed
 * from picture to picture (each picture's mean of them is the next
 * picture's centre). Found on the board: a pale warm surface (plywood)
 * beside a white wall pulled the mean of all neutral pixels to U -0.7,
 * V -1.1 while the wall itself was still green at U 0.1, V -3.4, and the
 * gains stopped there. The most common pale colour is the wall.
 * Holding: with too few neutral pixels in view the gains stay as they are;
 * a scene without white must not be turned grey. Only after HOLD_MAX such
 * pictures in a row does the search start again, because then the light
 * has probably changed.
 *
 * The figures were found with tools/cam_lab.py on an OV2640 under a room's
 * LED lamp (December 2026), with this method run from a computer: from
 * the gains 40/40, 42/71, 5E/54 and 30/30 (red/blue, hex) the search ended
 * at 3D/56 or 3D/57 in 8 to 11 pictures. The mean U of a white wall moved
 * by about 95 counts and its mean V by about 58 for a gain e times as
 * large, which is where SEARCH_DIV comes from: a step of error * gain / 96
 * is the whole way for blue and about 0.6 of it for red.
 */
#include "cam3a.h"

#include <string.h>

/* The grid of pixels that are looked at: this many columns and rows,
 * whatever the picture's size. */
#define GRID_X              20
#define GRID_Y              30

#define Y_MIN               64      /* darker pixels have too little colour signal */
#define Y_MAX               240     /* brighter ones may be clipped in one colour */
#define Y_CLIPPED           250

#define LIMIT_SEARCH        40
#define LIMIT_TRACK         24
#define LIMIT_WIDEST        64      /* at the first search, with too few neutral pixels */
#define LIMIT_WIDEN         16

/* A neutral share below 1 in MIN_SHARE means: do not trust this picture. */
#define MIN_SHARE           20

/* Searching: step = error * gain / SEARCH_DIV, at most gain / SEARCH_MAX. */
#define SEARCH_DIV          96
#define SEARCH_MAX          8
#define SEARCH_CALM         2       /* pictures without a step before tracking begins */

/* Tracking: how far from the most common pale colour a pixel may be, as
 * |dU| + |dV|, to count for the error. */
#define CORE                6

/* Tracking: smoothed error (times 16) above which a gain moves by one.
 * One unit of gain moves the error by about 16, so this cannot hunt. */
#define TRACK_ERR_X16       16
#define TRACK_SMOOTH        4       /* new = old + (now - old) / TRACK_SMOOTH */

/* An error this large while tracking means the light changed: search. */
#define TRACK_LOST_X16      (10 * 16)

#define HOLD_MAX            40      /* pictures */

/* Pictures to ignore after the gains changed: the next one may have
 * begun before the sensor took the new gains, and steering by it would
 * make the same step twice. */
#define SETTLE              1

#define GAIN_R_MIN          0x30
#define GAIN_R_MAX          0x80
#define GAIN_B_MIN          0x30
#define GAIN_B_MAX          0xA0

/* Under a room's LED lamp the search ended here. */
#define START_R             0x3D
#define START_B             0x56

void cam3a_init(cam3a_t *wb, const cam3a_gains_t *start)
{
    memset(wb, 0, sizeof(*wb));
    wb->gains.r = start != NULL ? start->r : START_R;
    wb->gains.g = CAM3A_GAIN_ONE;
    wb->gains.b = start != NULL ? start->b : START_B;
    wb->state = CAM3A_SEARCH;
    wb->limit = LIMIT_SEARCH;
}

void cam3a_set_target(cam3a_t *wb, int du, int dv)
{
    wb->target_u = (int8_t)(du < -10 ? -10 : du > 10 ? 10 : du);
    wb->target_v = (int8_t)(dv < -10 ? -10 : dv > 10 ? 10 : dv);
}

void cam3a_begin(cam3a_t *wb, int width, int height)
{
    int pairs = width / 2;
    int step_pairs = pairs / GRID_X > 0 ? pairs / GRID_X : 1;
    wb->line = (uint16_t)(width * 2);
    wb->step_x = (uint16_t)(step_pairs * 4);
    wb->step_y = (uint16_t)(height / GRID_Y > 0 ? height / GRID_Y : 1);
    wb->size = (uint32_t)width * (uint32_t)height * 2u;
    wb->pos = 0;
    wb->next = 0;
    wb->seen = wb->neutral = wb->clipped = wb->core = 0;
    wb->sum_u = wb->sum_v = wb->core_u = wb->core_v = 0;
    wb->sum_y = 0;
}

void cam3a_feed(cam3a_t *wb, const uint8_t *yuyv, size_t len)
{
    uint32_t end = wb->pos + (uint32_t)len;
    if (wb->size == 0) {
        return;                 /* no picture was begun */
    }
    if (end > wb->size) {
        end = wb->size;
    }
    while (wb->next + 4 <= end) {
        if (wb->next >= wb->pos) {
            const uint8_t *p = yuyv + (wb->next - wb->pos);
            int y = p[0], u = p[1] - 128, v = p[3] - 128;
            int colour = (u < 0 ? -u : u) + (v < 0 ? -v : v);
            wb->seen++;
            wb->sum_y += (uint32_t)y;
            if (y >= Y_CLIPPED) {
                wb->clipped++;
            }
            if (y >= Y_MIN && y < Y_MAX && colour <= wb->limit) {
                int cu = u * 16 - wb->centre_u, cv = v * 16 - wb->centre_v;
                wb->neutral++;
                wb->sum_u += u;
                wb->sum_v += v;
                if ((cu < 0 ? -cu : cu) + (cv < 0 ? -cv : cv) <= CORE * 16) {
                    wb->core++;
                    wb->core_u += u;
                    wb->core_v += v;
                }
            }
        }
        /* The next pixel of the grid: along the row, then down. */
        uint32_t row_start = wb->next - wb->next % wb->line;
        uint32_t col = wb->next - row_start + wb->step_x;
        if (col + 4 > wb->line) {
            wb->next = row_start + (uint32_t)wb->line * wb->step_y;
        } else {
            wb->next = row_start + col;
        }
    }
    wb->pos += (uint32_t)len;
}

static int clamp(int value, int low, int high)
{
    return value < low ? low : value > high ? high : value;
}

/* value / div, rounded to the nearest whole number. */
static int div_round(int value, int div)
{
    return value >= 0 ? (value + div / 2) / div : -((-value + div / 2) / div);
}

static void search_again(cam3a_t *wb)
{
    wb->state = CAM3A_SEARCH;
    wb->limit = LIMIT_SEARCH;
    wb->calm = 0;
    wb->hold = 0;
}

bool cam3a_end(cam3a_t *wb, cam3a_gains_t *gains)
{
    if (wb->size == 0 || wb->pos < wb->size || wb->seen == 0) {
        wb->size = 0;
        return false;
    }
    wb->size = 0;               /* a second call without a new picture does nothing */
    if (wb->skip > 0) {
        wb->skip--;
        return false;
    }

    cam3a_stats_t *st = &wb->stats;
    st->seen = wb->seen;
    st->neutral = wb->neutral;
    st->du_x16 = wb->neutral > 0 ? (int16_t)(wb->sum_u * 16 / (int32_t)wb->neutral) : 0;
    st->dv_x16 = wb->neutral > 0 ? (int16_t)(wb->sum_v * 16 / (int32_t)wb->neutral) : 0;
    st->y_mean = (uint8_t)(wb->sum_y / wb->seen);
    st->clipped = (uint8_t)((uint32_t)wb->clipped * 100u / wb->seen);

    int r = wb->gains.r, b = wb->gains.b;
    bool few = (uint32_t)wb->neutral * MIN_SHARE < wb->seen;

    /* The error to steer by, and the centre for the next picture. */
    int du = st->du_x16, dv = st->dv_x16;
    if (wb->state == CAM3A_TRACK && (uint32_t)wb->core * MIN_SHARE >= wb->seen) {
        du = wb->core_u * 16 / (int32_t)wb->core;
        dv = wb->core_v * 16 / (int32_t)wb->core;
    }
    if (!few) {
        wb->centre_u = (int16_t)du;
        wb->centre_v = (int16_t)dv;
    }
    du -= wb->target_u * 16;
    dv -= wb->target_v * 16;

    if (wb->state == CAM3A_HOLD) {
        if (!few) {
            wb->state = CAM3A_TRACK;
            wb->hold = 0;
        } else if (++wb->hold >= HOLD_MAX) {
            search_again(wb);
        }
        return false;
    }
    if (wb->state == CAM3A_TRACK) {
        if (few) {
            wb->state = CAM3A_HOLD;
            wb->hold = 0;
            return false;
        }
        wb->err_u = (int16_t)(wb->err_u + (du - wb->err_u) / TRACK_SMOOTH);
        wb->err_v = (int16_t)(wb->err_v + (dv - wb->err_v) / TRACK_SMOOTH);
        if (wb->err_u > TRACK_LOST_X16 || wb->err_u < -TRACK_LOST_X16 ||
            wb->err_v > TRACK_LOST_X16 || wb->err_v < -TRACK_LOST_X16) {
            search_again(wb);
            return false;
        }
        if (wb->err_v >= TRACK_ERR_X16) {
            r--;
        } else if (wb->err_v <= -TRACK_ERR_X16) {
            r++;
        }
        if (wb->err_u >= TRACK_ERR_X16) {
            b--;
        } else if (wb->err_u <= -TRACK_ERR_X16) {
            b++;
        }
    } else {
        if (few) {
            /* Too few to steer by. At the first search the gains may be
             * far off, so paler pixels count as neutral too; later the
             * gains were right once, and a scene without white must not
             * be turned grey. */
            if (!wb->locked) {
                wb->limit = (uint8_t)clamp(wb->limit + LIMIT_WIDEN, LIMIT_SEARCH, LIMIT_WIDEST);
            }
            wb->calm = 0;
            return false;
        }
        r -= clamp(div_round(dv * r, SEARCH_DIV * 16), -(r / SEARCH_MAX), r / SEARCH_MAX);
        b -= clamp(div_round(du * b, SEARCH_DIV * 16), -(b / SEARCH_MAX), b / SEARCH_MAX);
    }
    r = clamp(r, GAIN_R_MIN, GAIN_R_MAX);
    b = clamp(b, GAIN_B_MIN, GAIN_B_MAX);

    if (r == wb->gains.r && b == wb->gains.b) {
        if (wb->state == CAM3A_SEARCH && ++wb->calm >= SEARCH_CALM) {
            if (wb->limit > LIMIT_SEARCH) {
                wb->limit = LIMIT_SEARCH;       /* found with a widened view: now the usual one */
                wb->calm = 0;
            } else {
                wb->state = CAM3A_TRACK;
                wb->limit = LIMIT_TRACK;
                wb->locked = 1;
                wb->err_u = wb->err_v = 0;
            }
        }
        return false;
    }
    wb->calm = 0;
    if (wb->state == CAM3A_TRACK) {
        wb->err_u = wb->err_v = 0;              /* measure the new gains afresh */
    }
    wb->gains.r = (uint8_t)r;
    wb->gains.b = (uint8_t)b;
    wb->skip = SETTLE;
    *gains = wb->gains;
    return true;
}

void cam3a_get_gains(const cam3a_t *wb, cam3a_gains_t *gains)
{
    *gains = wb->gains;
}

void cam3a_get_stats(const cam3a_t *wb, cam3a_stats_t *stats)
{
    *stats = wb->stats;
}

cam3a_state_t cam3a_state(const cam3a_t *wb)
{
    return (cam3a_state_t)wb->state;
}

/* ---- Exposure in whole flickers of the lamps ---------------------------- */

/* A longer exposure is chosen whenever the gain is expected to stay at
 * 1.25 or above afterwards: the longest exposure gives the lowest gain,
 * and with it the least noise. A shorter one is chosen only at a gain of
 * 1.0 with a picture that is too bright, so the two can never take turns. */
#define AE_GAIN_AFTER_X16   20
/* One flicker is halved at most this often: down to one line for a
 * flicker of up to 256 lines. */
#define AE_HALVINGS_MAX     8

static unsigned ae_lines(const cam3a_ae_t *ae, unsigned flickers, unsigned halvings)
{
    /* A halved flicker is rounded up: no step is then more than twice the
     * next one, which a gain limit of 2 can still bridge. */
    unsigned one = (ae->flicker_x16 + 8u) / 16u;
    unsigned lines = flickers > 0 ? (flickers * ae->flicker_x16 + 8u) / 16u
                                  : (one + (1u << halvings) - 1u) >> halvings;
    lines = lines > ae->max_lines ? ae->max_lines : lines;
    return lines > 0 ? lines : 1;
}

void cam3a_ae_init(cam3a_ae_t *ae, unsigned flicker_x16, unsigned max_lines)
{
    memset(ae, 0, sizeof(*ae));
    ae->flicker_x16 = (uint16_t)(flicker_x16 > 0 ? flicker_x16 : 16);
    ae->max_lines = (uint16_t)(max_lines > 0 ? max_lines : 1);
    /* Whole flickers that fit; none if one flicker is longer than a frame. */
    unsigned fit = ((unsigned)ae->max_lines * 16u + 8u) / ae->flicker_x16;
    ae->flickers = (uint8_t)(fit > 255 ? 255 : fit);
    ae->lines = (uint16_t)ae_lines(ae, ae->flickers, 0);
}

bool cam3a_ae_step(cam3a_ae_t *ae, unsigned gain_x16, unsigned gain_max_x16, int light)
{
    unsigned fit = ((unsigned)ae->max_lines * 16u + 8u) / ae->flicker_x16;
    /* The next longer and the next shorter exposure, if there is one. */
    unsigned up_f = ae->flickers, up_h = ae->halvings, down_f = ae->flickers, down_h = ae->halvings;
    if (ae->halvings > 0) {
        up_h--;
        if (up_h == 0 && fit > 0) {
            up_f = 1;
        }
    } else if (ae->flickers < fit && ae->flickers < 255) {
        up_f++;
    }
    if (ae->flickers > 1) {
        down_f--;
    } else if (ae->halvings < AE_HALVINGS_MAX) {
        down_f = 0;
        down_h++;
    }
    unsigned up = ae_lines(ae, up_f, up_h), down = ae_lines(ae, down_f, down_h);

    /* Longer: the gain would still be above 1 afterwards, or the gain is
     * at its limit and the picture is still too dark. */
    bool more = up > ae->lines &&
                (gain_x16 * ae->lines >= AE_GAIN_AFTER_X16 * up ||
                 (gain_x16 * 16u >= gain_max_x16 * 15u && light < 0));
    /* Shorter: the gain cannot fall any further and the picture is too bright. */
    bool less = down < ae->lines && gain_x16 <= 16 && light > 0;

    ae->more = (uint8_t)(more ? ae->more + 1 : 0);
    ae->less = (uint8_t)(less ? ae->less + 1 : 0);
    if (ae->more >= CAM3A_AE_PICTURES) {
        ae->flickers = (uint8_t)up_f;
        ae->halvings = (uint8_t)up_h;
        ae->lines = (uint16_t)up;
    } else if (ae->less >= CAM3A_AE_PICTURES) {
        ae->flickers = (uint8_t)down_f;
        ae->halvings = (uint8_t)down_h;
        ae->lines = (uint16_t)down;
    } else {
        return false;
    }
    ae->more = ae->less = 0;
    return true;
}

/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/*
 * cam3a - white balance for a camera, worked out from its pictures, and
 * an exposure that lasts whole flickers of the lamps (at the end of this
 * file).
 *
 * A sensor that balances colours by itself usually assumes that the scene
 * averages to grey. A large coloured object breaks that: with two red
 * boxes in view, an OV2640 showed a white wall as R 149, G 169, B 158.
 * This component looks only at pixels that are bright and nearly without
 * colour (white walls, paper, ceilings) and steers the sensor's red and
 * blue gains until those pixels have no colour at all. A first version of
 * it, run from a computer on the same scene, brought the wall to R 162,
 * G 164, B 165.
 *
 * It never needs a whole picture. The bytes of a YUYV picture are fed in
 * pieces as they pass by, and only 600 pixels of each picture are looked
 * at, whatever its size. All state is in cam3a_t (80 bytes); nothing is
 * allocated and no operating system call is made. The caller writes the
 * gains to the sensor.
 *
 * Typical use, for every picture:
 *
 *     cam3a_begin(&wb, width, height);
 *     while (bytes of the picture arrive)
 *         cam3a_feed(&wb, piece, len);
 *     if (cam3a_end(&wb, &gains))
 *         write gains.r, gains.g and gains.b to the sensor;
 *
 * A picture that was not fed completely is ignored by cam3a_end().
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* A gain of 1.0. */
#define CAM3A_GAIN_ONE      64

/* Colour gains, in units of 1/64. Green stays at CAM3A_GAIN_ONE. */
typedef struct {
    uint8_t r, g, b;
} cam3a_gains_t;

/* What the last complete picture measured. */
typedef struct {
    uint16_t seen;          /* pixels looked at */
    uint16_t neutral;       /* of those: bright and nearly without colour */
    int16_t du_x16;         /* mean of U - 128 over the neutral ones, times 16 */
    int16_t dv_x16;         /* the same for V */
    uint8_t y_mean;         /* mean brightness of the pixels looked at */
    uint8_t clipped;        /* per cent of them at 250 or above */
} cam3a_stats_t;

typedef enum {
    CAM3A_SEARCH,           /* far from balance: wide view of "neutral", large steps */
    CAM3A_TRACK,            /* balanced: narrow view, one small step at a time */
    CAM3A_HOLD,             /* too few neutral pixels in view: the gains stay */
} cam3a_state_t;

/* All state. Set it up with cam3a_init(); do not change the fields. */
typedef struct {
    cam3a_gains_t gains;
    uint8_t state;          /* cam3a_state_t */
    uint8_t limit;          /* how far |U-128| + |V-128| may be for "neutral" */
    uint8_t hold;           /* pictures spent in CAM3A_HOLD */
    uint8_t calm;           /* pictures in a row without a step, while searching */
    uint8_t locked;         /* tracking was reached at least once */
    uint8_t skip;           /* pictures still to ignore after a change of the gains */
    int16_t err_u, err_v;   /* smoothed error of U and V, times 16, while tracking */
    int16_t centre_u, centre_v; /* the most common pale colour, as U - 128 and V - 128 times 16 */
    int8_t target_u, target_v;  /* where white is to end up: see cam3a_set_target() */
    /* the picture being fed */
    uint32_t size;          /* its bytes; 0: none */
    uint32_t pos;           /* bytes fed so far */
    uint32_t next;          /* where the next pixel to look at starts */
    uint16_t line;          /* bytes in a row */
    uint16_t step_x;        /* bytes from one pixel looked at to the next */
    uint16_t step_y;        /* rows from one row looked at to the next */
    uint16_t seen, neutral, clipped, core;
    int32_t sum_u, sum_v, core_u, core_v;
    uint32_t sum_y;
    cam3a_stats_t stats;
} cam3a_t;

/*
 * Start. `start` gives the gains to begin with, for example those a
 * former run ended with; NULL begins with gains measured under a room's
 * LED lamp.
 */
void cam3a_init(cam3a_t *wb, const cam3a_gains_t *start);

/*
 * Where white surfaces are to end up, as U - 128 and V - 128. 0 and 0 is
 * white without any colour. A phone showed the white of a room's LED lamp
 * warmer, at about -8 and 6. Values beyond 10 are cut off.
 */
void cam3a_set_target(cam3a_t *wb, int du, int dv);

/* A new picture of width x height pixels in YUYV begins. */
void cam3a_begin(cam3a_t *wb, int width, int height);

/*
 * The next bytes of the picture, in order. Pieces may have any length
 * divisible by 4; the last one may be shorter. Bytes after the picture's
 * end are ignored.
 */
void cam3a_feed(cam3a_t *wb, const uint8_t *yuyv, size_t len);

/*
 * The picture is complete. Returns true if the gains should change, with
 * the new ones in *gains; the caller then writes them to the sensor.
 * Returns false, and leaves *gains alone, if they stay or if the picture
 * was not fed completely.
 */
bool cam3a_end(cam3a_t *wb, cam3a_gains_t *gains);

/* The gains in use. */
void cam3a_get_gains(const cam3a_t *wb, cam3a_gains_t *gains);

/* What the last complete picture measured. */
void cam3a_get_stats(const cam3a_t *wb, cam3a_stats_t *stats);

/* CAM3A_SEARCH, CAM3A_TRACK or CAM3A_HOLD. */
cam3a_state_t cam3a_state(const cam3a_t *wb);

/* ---- Exposure in whole flickers of the lamps ---------------------------- */

/*
 * Lamps on mains power flicker at twice the mains frequency. A sensor
 * that reads one row after the other shows that as moving bands, unless
 * the exposure lasts a whole number of flickers. For a sensor that sets
 * its gain by itself but whose exposure the caller sets, this chooses the
 * exposure: as many whole flickers as keep the gain low, fewer when the
 * scene is bright, and a half, a quarter and so on of one flicker when
 * even one is too long (daylight, where nothing flickers).
 *
 * It needs no pixels: only the gain the sensor has arrived at and whether
 * the sensor finds its picture too dark or too bright. The exposure moves
 * one step at a time, and only after CAM3A_AE_PICTURES pictures in a row
 * asked for the same, so that the sensor's gain has settled in between.
 *
 * Typical use, for every picture:
 *
 *     if (cam3a_ae_step(&ae, gain_x16, gain_max_x16, light))
 *         write ae.lines to the sensor as its exposure;
 *
 * The rules were tried on a computer against a model of a sensor's gain
 * control, not on a camera.
 */

/* Pictures in a row that must ask for the same step. */
#define CAM3A_AE_PICTURES   4

/* All state. Set it up with cam3a_ae_init(); read `lines` and `flickers`,
 * and do not change the fields. */
typedef struct {
    uint16_t flicker_x16;   /* lines of the sensor in one flicker, times 16 */
    uint16_t max_lines;     /* the longest exposure the sensor's frame allows */
    uint16_t lines;         /* the exposure to use, in lines */
    uint8_t flickers;       /* whole flickers it lasts; 0: less than one */
    uint8_t halvings;       /* then: how often one flicker was halved */
    uint8_t more, less;     /* pictures in a row that asked for a longer, a shorter exposure */
} cam3a_ae_t;

/*
 * Start with the longest exposure of whole flickers that fits, which is
 * right for a room. flicker_x16: the sensor's lines in one flicker (1/100
 * or 1/120 s), times 16. max_lines: the longest exposure, usually the
 * lines of a frame minus one.
 */
void cam3a_ae_init(cam3a_ae_t *ae, unsigned flicker_x16, unsigned max_lines);

/*
 * One picture was taken with ae->lines. gain_x16: the gain the sensor
 * used, times 16. gain_max_x16: the highest gain it may use. light: below
 * 0 if the sensor finds the picture too dark, above 0 if too bright, 0 if
 * right. Returns true if the exposure changed: write ae->lines to the
 * sensor. Returns false if it stays.
 */
bool cam3a_ae_step(cam3a_ae_t *ae, unsigned gain_x16, unsigned gain_max_x16, int light);

#ifdef __cplusplus
}
#endif

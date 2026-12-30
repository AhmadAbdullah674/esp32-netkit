/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/*
 * tnr - less noise in a camera's pictures, by mixing each picture with the
 * one before it (a temporal noise filter).
 *
 * A sensor's noise is different in every picture, and the scene mostly is
 * not. So each byte of a new picture is moved towards the same byte of the
 * last picture that was handed out: by a half (brightness) or three
 * quarters (colour) of the way when the two are close, by less when they
 * are further apart, and not at all from a difference of 9 (brightness) or
 * 12 (colour), which is a real change and passes untouched. The filter is
 * strongest on colour, where the sensor's noise is largest and the eye
 * sees a short trail least.
 *
 * It works in place on YUYV pictures (Y0 U Y1 V for each pair of pixels)
 * and never needs a whole new picture: the bytes are fed in pieces as they
 * pass by. What it does need is the last picture, width * height * 2
 * bytes, which the caller provides: 38400 bytes at 160 x 120. Nothing is
 * allocated and no operating system call is made.
 *
 * Typical use:
 *
 *     static uint8_t last[TNR_BYTES(160, 120)];
 *     tnr_t tnr;
 *     tnr_init(&tnr, last, 160, 120);
 *     for every picture {
 *         tnr_begin(&tnr);
 *         while (bytes of the picture arrive)
 *             tnr_feed(&tnr, piece, len);      // changes the piece
 *     }
 *
 * The first picture passes as it is. Measure the picture (exposure, white
 * balance) on the bytes before they are fed, not after: the filter hides
 * a part of every change for a few pictures.
 *
 * What it costs and gives. On a computer, with pictures of a still scene
 * made there (noise of 1.3 counts in Y and 1.75 in U and V, standard
 * deviation of one pixel over 240 pictures): 0.85 in Y and 0.81 in U and V
 * afterwards, with no shift of the mean. A part of the picture that
 * changes by 3 to 8 counts leaves a trail of 1 to 2 counts in the next
 * picture, which is gone after four; a change of 12 or more leaves none.
 * A step in brightness of 5 % lags by 1.6 counts and is gone in 8
 * pictures; 10 % or more passes at once. None of this was measured on a
 * camera.
 *
 * A tnr_t is used by one task.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The memory tnr_init() needs for pictures of this size, in bytes. */
#define TNR_BYTES(width, height)    ((size_t)(width) * (size_t)(height) * 2u)

/* All state. Set it up with tnr_init(); do not change the fields. */
typedef struct {
    uint8_t *last;          /* the last picture handed out */
    uint32_t size;          /* bytes of one picture */
    uint32_t pos;           /* bytes of the present picture fed so far */
    uint32_t done;          /* how far the present picture was filtered */
    uint16_t pairs;         /* pairs of pixels in a row */
    uint8_t count;          /* pictures begun; it sets the pattern of the rounding */
    uint8_t primed;         /* `last` holds a whole picture */
} tnr_t;

/*
 * Start. `memory` is TNR_BYTES(width, height) bytes that stay the filter's
 * for as long as it is used. The width must be even.
 */
void tnr_init(tnr_t *t, uint8_t *memory, int width, int height);

/*
 * Forget the last picture: the next one passes as it is. For a change
 * that makes the old picture useless, for example another scene after a
 * long pause.
 */
void tnr_restart(tnr_t *t);

/* A new picture begins. */
void tnr_begin(tnr_t *t);

/*
 * The next bytes of the picture, in order; they are changed in place.
 * Pieces may have any length. Bytes after the picture's end are left as
 * they are.
 */
void tnr_feed(tnr_t *t, uint8_t *yuyv, size_t len);

/*
 * The present picture is fed again from its first byte, for example
 * because it is read from the camera's memory a second time. The bytes
 * that were fed before come out as they came out then; they are not
 * filtered twice.
 */
void tnr_rewind(tnr_t *t);

/*
 * What the filter makes of one byte: `now` from the new picture and
 * `last` from the one before. colour: the byte is U or V, not Y. `round`
 * selects one of four ways to round (its lowest two bits count); the
 * filter uses each in turn, so that over four pictures nothing is lost in
 * the rounding. The result always lies between `now` and `last`.
 */
uint8_t tnr_mix(uint8_t now, uint8_t last, bool colour, unsigned round);

#ifdef __cplusplus
}
#endif

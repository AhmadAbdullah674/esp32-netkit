/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/*
 * tnr implementation. See tnr.h.
 *
 * Each byte becomes now + keep / 4 * (last - now), where `keep` falls
 * with the difference. The result is stored as the next picture's `last`,
 * so the filter remembers more than one picture (a recursive filter): on
 * a still scene a byte ends up as the mean of many pictures.
 *
 * Rounding. With 8 bits for `last`, rounding to the nearest value loses
 * the small differences: a level that moves by one count would never be
 * followed, and rounding halves upward shifts the mean by half a count.
 * So the division by 4 rounds down after adding 0, 1, 2 or 3, a different
 * one for neighbouring bytes and for each of four pictures in turn (an
 * ordered dither). The four results of one byte add up to exactly
 * keep * (last - now), so the mean is right and nothing stays stuck.
 *
 * The values of `keep` are a choice between noise and trails, made with a
 * test on a computer and not yet looked at on a camera. A stronger
 * brightness filter (2 becomes 3 in KEEP_Y) gives less grain and trails
 * twice as long. The curve of ffmpeg's hqdn3d was tried there as well and
 * is too weak on colour without its other half, which smooths within a
 * picture.
 */
#include "tnr.h"

#include <string.h>

/* The share of the old value that is kept, in quarters, by the difference
 * between old and new (0 to 15; above that nothing is kept). */
static const uint8_t KEEP_Y[16] = { 2, 2, 2, 2, 2, 2, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0 };
static const uint8_t KEEP_C[16] = { 3, 3, 3, 3, 3, 3, 3, 3, 2, 2, 1, 1, 0, 0, 0, 0 };

static inline uint8_t mix(uint8_t now, uint8_t last, const uint8_t *keep, unsigned round)
{
    int d = (int)last - (int)now;
    unsigned a = (unsigned)(d < 0 ? -d : d);
    if (a > 15 || keep[a] == 0) {
        return now;
    }
    /* + 1024 and - 256 make the shift round down for negative values too. */
    return (uint8_t)(now + (((keep[a] * d + (int)(round & 3) + 1024) >> 2) - 256));
}

uint8_t tnr_mix(uint8_t now, uint8_t last, bool colour, unsigned round)
{
    return mix(now, last, colour ? KEEP_C : KEEP_Y, round);
}

void tnr_init(tnr_t *t, uint8_t *memory, int width, int height)
{
    memset(t, 0, sizeof(*t));
    t->last = memory;
    t->size = (uint32_t)TNR_BYTES(width, height);
    t->pairs = (uint16_t)(width / 2 > 0 ? width / 2 : 1);
}

void tnr_restart(tnr_t *t)
{
    t->primed = 0;
    t->done = 0;
    t->pos = 0;
}

void tnr_begin(tnr_t *t)
{
    if (t->size > 0 && t->done >= t->size) {
        t->primed = 1;          /* a whole picture has passed */
    }
    t->pos = 0;
    t->done = 0;
    t->count++;
}

void tnr_rewind(tnr_t *t)
{
    t->pos = 0;
}

/* The way to round for the byte at `pos`: it depends on the place in the
 * row, the row and the picture. The four bytes of a pair of pixels are
 * Y0 U Y1 V. */
static unsigned round_at(const tnr_t *t, uint32_t pos)
{
    uint32_t pair = pos / 4;
    unsigned x = pair % t->pairs;
    unsigned p = 2u * (pair / t->pairs) + 3u * t->count;
    switch (pos % 4) {
    case 0:  return p + 2 * x;
    case 1:  return p + x;
    case 2:  return p + 2 * x + 1;
    default: return p + x + 2;
    }
}

void tnr_feed(tnr_t *t, uint8_t *yuyv, size_t len)
{
    if (t->pos >= t->size) {
        return;
    }
    if (len > t->size - t->pos) {
        len = t->size - t->pos;
    }
    /* Bytes that were fed before, after tnr_rewind(): as they came out. */
    if (t->pos < t->done) {
        size_t n = t->done - t->pos < len ? t->done - t->pos : len;
        memcpy(yuyv, t->last + t->pos, n);
        t->pos += (uint32_t)n;
        yuyv += n;
        len -= n;
    }
    uint8_t *last = t->last + t->pos;
    uint32_t pos = t->pos;
    t->pos += (uint32_t)len;
    if (t->pos > t->done) {
        t->done = t->pos;
    }
    if (!t->primed) {
        memcpy(last, yuyv, len);        /* the first picture: keep it, change nothing */
        return;
    }
    size_t i = 0;
    /* Up to the start of a pair of pixels, byte by byte. */
    for (; i < len && (pos + i) % 4 != 0; i++) {
        bool colour = ((pos + i) & 1) != 0;
        yuyv[i] = last[i] = mix(yuyv[i], last[i], colour ? KEEP_C : KEEP_Y, round_at(t, pos + (uint32_t)i));
    }
    /* Whole pairs. */
    if (i + 4 <= len) {
        uint32_t pair = (pos + (uint32_t)i) / 4;
        unsigned x = pair % t->pairs;
        unsigned p = 2u * (pair / t->pairs) + 3u * t->count;
        for (; i + 4 <= len; i += 4) {
            yuyv[i] = last[i] = mix(yuyv[i], last[i], KEEP_Y, p + 2 * x);
            yuyv[i + 1] = last[i + 1] = mix(yuyv[i + 1], last[i + 1], KEEP_C, p + x);
            yuyv[i + 2] = last[i + 2] = mix(yuyv[i + 2], last[i + 2], KEEP_Y, p + 2 * x + 1);
            yuyv[i + 3] = last[i + 3] = mix(yuyv[i + 3], last[i + 3], KEEP_C, p + x + 2);
            if (++x == t->pairs) {
                x = 0;
                p += 2;
            }
        }
    }
    /* What is left of a piece that ends within a pair. */
    for (; i < len; i++) {
        bool colour = ((pos + i) & 1) != 0;
        yuyv[i] = last[i] = mix(yuyv[i], last[i], colour ? KEEP_C : KEEP_Y, round_at(t, pos + (uint32_t)i));
    }
}

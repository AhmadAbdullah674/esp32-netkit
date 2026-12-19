/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/*
 * h264_ipcm - writes H.264 video without compressing it.
 *
 * A real H.264 encoder is too heavy for this device. H.264 also allows a
 * picture to be sent as plain samples (macroblock type I_PCM), and every
 * decoder must play that. This module writes such a stream: Baseline
 * profile, 4:2:0, one slice for each row of macroblocks (16 lines), so a
 * picture can be written strip by strip without holding it in memory.
 *
 * Two kinds of picture:
 *   key    every macroblock is sent. Its size depends only on the picture
 *          size, so it is known before the first line arrives.
 *   delta  only macroblocks that changed are sent; the others are marked
 *          "skip", which tells the decoder to keep what it shows.
 *
 * This file knows nothing about cameras, files or networks. It produces
 * the few bytes that go before, between and after the macroblocks; the
 * caller puts each macroblock's 384 samples in between:
 *
 *     h264_begin_picture(&h, true);
 *     for each row:
 *         n = h264_slice_head(&h, row, 0, true, out);       then 384 samples
 *         for each further macroblock:
 *             n = h264_mb_gap(&h, 0, true, out);            then 384 samples
 *         n = h264_mb_gap(&h, 0, false, out);               ends the slice
 *
 * A macroblock is 256 luma samples (16 rows of 16), then 64 Cb, then 64 Cr
 * (8 rows of 8 each). No sample may be 0: write 1 instead. (Two zero bytes
 * in a row have a meaning of their own in H.264; with no zero samples the
 * sizes stay exactly predictable.)
 *
 * Pure C, no operating system calls.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define H264_MB_BYTES   384     /* samples of one macroblock */
#define H264_HEAD_MAX   16      /* most bytes h264_slice_head() writes */
#define H264_GAP_MAX    8       /* most bytes h264_mb_gap() writes */
#define H264_PARAM_MAX  24      /* most bytes h264_sps() or h264_pps() writes */

typedef struct {
    uint16_t width, height;     /* of the picture shown, in pixels */
    uint16_t mb_cols, mb_rows;  /* macroblocks across and down (the last row may be partly hidden) */
    uint8_t frame_num;          /* of the picture being written */
    uint8_t idr_id;
    bool key;                   /* the picture being written is a key picture */
} h264_t;

/* width and height must be even. Returns false otherwise. */
bool h264_init(h264_t *h, int width, int height);

/* The two parameter sets that describe the stream to a decoder (one NAL
 * unit each, without a start code or length). Return the length. */
size_t h264_sps(const h264_t *h, uint8_t out[H264_PARAM_MAX]);
size_t h264_pps(const h264_t *h, uint8_t out[H264_PARAM_MAX]);

/* Start the next picture. The first picture must be a key picture. */
void h264_begin_picture(h264_t *h, bool key);

/*
 * The start of the slice for macroblock row `row`: NAL header, slice
 * header, and what leads up to its first sent macroblock.
 *   skip_run  macroblocks skipped before that one (delta pictures only)
 *   coded     true: 384 samples follow. false: the slice has no sent
 *             macroblock at all, and this call completes it (skip_run is
 *             then the whole row).
 * Returns the length, at most H264_HEAD_MAX.
 */
size_t h264_slice_head(const h264_t *h, int row, unsigned skip_run, bool coded, uint8_t *out);

/*
 * What follows a macroblock's samples.
 *   coded true:  skip_run macroblocks are skipped, then 384 samples follow.
 *   coded false: skip_run macroblocks are skipped, and the slice ends.
 * Returns the length, at most H264_GAP_MAX.
 */
size_t h264_mb_gap(const h264_t *h, unsigned skip_run, bool coded, uint8_t *out);

/* Size of one slice of a key picture (the NAL unit, without start code or
 * length), and of all its slices together when each is preceded by 4
 * bytes (a length or a start code). Every key picture has this size; it
 * may be asked for at any time after h264_init(). */
size_t h264_key_slice_size(const h264_t *h, int row);
size_t h264_key_picture_size(const h264_t *h);

#ifdef __cplusplus
}
#endif

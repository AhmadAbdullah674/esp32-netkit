/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/*
 * h264e - an H.264 encoder that compresses, small enough for this device.
 *
 * h264_ipcm writes H.264 without compressing it. This one compresses:
 * Baseline profile, 4:2:0, CAVLC, one slice for each picture. It takes
 * pictures as the kit's frame sources deliver them, YUYV in strips of 16
 * lines, and never holds a whole source picture.
 *
 *   Key pictures   every macroblock (16 x 16 pixels) is predicted from
 *                  its neighbours in the same picture (Intra 16x16, the
 *                  best of four ways for the brightness and of four for
 *                  the colour); what is left is transformed, quantised
 *                  and written with the standard's variable-length codes.
 *   Other pictures depend on `reference`:
 *     true   the encoder keeps the last picture as the decoder shows it
 *            (1.5 bytes a pixel). A macroblock that did not change is
 *            left out ("skip"); one that changed is sent as its
 *            difference from the last picture, or predicted from its
 *            neighbours if that is cheaper. There is no search for
 *            motion: the same place in the last picture is the only
 *            candidate, which suits a camera that stands still. "Did
 *            not change" is decided by the quantiser: what it would
 *            round to nothing is not sent, which takes a sensor's noise
 *            with it, more so the higher `qp` is. To save time, a
 *            macroblock also counts as unchanged without that look if
 *            no 4 x 4 block of it differs by more than three times what
 *            is sure to be rounded to nothing, and no block's mean moved
 *            by enough to be sent (at qp 26: a sum of 78 over the 16
 *            samples of a block, and 2.7 for the mean).
 *     false  no memory for the last picture (16 bytes a macroblock, and
 *            two lines). A macroblock is left out if the sums of its
 *            parts moved by less than `threshold`, else it is sent as a
 *            new one, predicted from those neighbours that were sent in
 *            the same picture. Costs more bits where things move.
 *
 * The motion vectors are all zero and there is one slice, so a skipped
 * macroblock is an exact copy. The loop filter against block edges is
 * off with `reference` (the encoder would have to run it too); without
 * `reference` it can be left on, at no cost to this device (`deblock`).
 * It has a price in the picture, though: the filter smooths the edge
 * between a macroblock that is sent and a still one beside it in every
 * picture, and the still one is never sent again, so it slowly blurs
 * until the next key picture. Measured on a computer next to a
 * macroblock that changed in every picture: 2.6 grey levels in the three
 * columns beside it after 39 pictures at qp 36, 0.1 at qp 26.
 *
 * Typical use, a picture of 160 x 120:
 *
 *     static uint8_t memory[H264E_BYTES(160, 120, true)];
 *     static uint8_t picture[8192];
 *     h264e_config_t cfg = { .width = 160, .height = 120, .qp = 26, .reference = true };
 *     h264e_t *enc = h264e_init(&cfg, memory, sizeof(memory));
 *     uint8_t sps[H264E_PARAM_MAX], pps[H264E_PARAM_MAX];
 *     size_t sps_len = h264e_sps(enc, sps), pps_len = h264e_pps(enc, pps);
 *
 *     for each picture:
 *         h264e_begin(enc, first_or_wanted, picture, sizeof(picture));
 *         for each 16 lines:
 *             h264e_rows(enc, yuyv, 16);           // 8 at the bottom of 120 lines
 *         size_t len = h264e_end(enc, &info);      // one NAL unit, in `picture`
 *
 * The output is NAL units without start codes or lengths: put 00 00 00 01
 * before each for a raw .h264 file, or the length as 4 bytes for MP4
 * (fmp4.h takes the parameter sets as they come from here).
 *
 * A picture always fits the buffer it is given. When the buffer runs
 * short, the macroblocks that are left are written in their shortest
 * form (a flat one in a key picture, "did not change" in the others),
 * the count of them is in h264e_picture_t, and with `picture_bytes` set
 * the next pictures are quantised more coarsely.
 *
 * Checked on a computer against ffmpeg's decoder (tools/h264e_check.py):
 * what the decoder shows is, byte for byte, the picture the encoder
 * holds. Not yet run on the ESP32; no time or memory was measured there.
 *
 * Pure C, no operating system calls, no memory taken by itself.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define H264E_PARAM_MAX     40      /* most bytes h264e_sps() or h264e_pps() writes */

/* Memory the encoder needs for itself: the fixed part, 12 bytes for each
 * macroblock across, and then either the last picture or 16 bytes for
 * each macroblock and two lines. 160 x 120: 33 KB with `reference`, 4 KB
 * without. 320 x 240: 118 KB and 8 KB. */
#define H264E_STATE_BYTES   2304
#define H264E_BYTES(width, height, reference) \
    ((size_t)H264E_STATE_BYTES + (size_t)(((width) + 15) / 16) * 12u + \
     ((reference) ? (size_t)(width) * (size_t)((((height) + 15) / 16) * 16) * 3u / 2u \
                  : (size_t)(width) * 2u + (size_t)(((width) + 15) / 16) * (size_t)(((height) + 15) / 16) * 16u))

/* The smallest buffer h264e_begin() accepts for a picture. */
#define H264E_PICTURE_MIN(width, height) \
    ((size_t)64 + (size_t)(((width) + 15) / 16) * (size_t)(((height) + 15) / 16) * 3u)

typedef struct {
    uint16_t width, height;     /* pixels, 16 to 4080 each. The width must be divisible by 16,
                                   the height by 2, and the picture must fit level 5.1 of the
                                   standard: at most 36864 macroblocks (3072 x 3072, for one) */
    uint8_t qp;                 /* how coarsely the picture is quantised: 10 (fine, many bits) to
                                   51 (coarse). 6 more halve the bits, roughly. 0: 26. From 42 on
                                   a rare block is quantised a little more coarsely than this, to
                                   stay in the range of numbers the standard allows a decoder */
    uint8_t qp_max;             /* with picture_bytes: the coarsest it may get. 0: 44, or `qp`
                                   if that is more */
    uint32_t picture_bytes;     /* the size to aim for, in bytes for a picture that is not a key
                                   picture (a key picture may take 4 times that). While pictures
                                   come out larger, qp rises above `qp`, up to qp_max; it comes
                                   back when they are smaller. 0: `qp` always */
    bool reference;             /* keep the last picture (see above) */
    uint8_t threshold;          /* without `reference`: how far the mean of a quarter of a
                                   macroblock, or of its colour, may move before it counts as
                                   changed. 0: any difference. A camera needs 2 or 3 */
    bool deblock;               /* without `reference`: leave the decoder's loop filter on */
} h264e_config_t;

/* What became of one picture. */
typedef struct {
    bool key;
    uint8_t qp;                 /* it was quantised with */
    uint16_t intra;             /* macroblocks predicted from their neighbours */
    uint16_t inter;             /* sent as a difference from the last picture */
    uint16_t skipped;           /* left out: they did not change */
    uint16_t plain;             /* sent as plain samples, because the codes would have been longer
                                   than the standard allows (3200 bits); they are in `intra` too */
    uint16_t squeezed;          /* written in their shortest form because the buffer ran short;
                                   they are counted in `intra` or `skipped` as well */
} h264e_picture_t;

typedef struct h264e h264e_t;

/*
 * Set an encoder up in `memory`, which must be at least
 * H264E_BYTES(width, height, reference) long and stay the encoder's for
 * as long as it is used. Returns NULL if a value of cfg is not allowed
 * or the memory is too small.
 */
h264e_t *h264e_init(const h264e_config_t *cfg, void *memory, size_t memory_bytes);

/* The two parameter sets that describe the stream to a decoder (one NAL
 * unit each, without a start code or length). Return the length. The
 * first one says that the samples use the full range, 0 to 255, as the
 * kit's frame sources deliver them. */
size_t h264e_sps(const h264e_t *enc, uint8_t out[H264E_PARAM_MAX]);
size_t h264e_pps(const h264e_t *enc, uint8_t out[H264E_PARAM_MAX]);

/*
 * Start a picture, which is written to `out` (at most `cap` bytes, at
 * least H264E_PICTURE_MIN). key: a key picture is wanted; the first
 * picture is one in any case. Returns false if the buffer is too small
 * or the picture before was not ended.
 */
bool h264e_begin(h264e_t *enc, bool key, uint8_t *out, size_t cap);

/*
 * The next lines of the picture, top to bottom: `lines` lines of YUYV,
 * width * 2 bytes each. Always 16, except at the bottom of a picture
 * whose height is not divisible by 16, where it is what is left. Returns
 * false if no picture was begun, if it has all its lines, or if `lines`
 * is not that number; the picture can then still be given its lines.
 */
bool h264e_rows(h264e_t *enc, const uint8_t *yuyv, int lines);

/*
 * End the picture. Returns the length of its NAL unit in `out`, or 0 if
 * lines are missing (the picture is then lost, and the next one is a key
 * picture). info may be NULL.
 */
size_t h264e_end(h264e_t *enc, h264e_picture_t *info);

/* The quantiser the next picture gets (it moves only with picture_bytes). */
int h264e_qp(const h264e_t *enc);

#ifdef __cplusplus
}
#endif

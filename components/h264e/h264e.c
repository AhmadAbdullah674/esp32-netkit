/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/* h264e implementation. See h264e.h.
 *
 * Names of fields, tables and sections in the comments are those of the
 * H.264 standard (ITU-T H.264). The decoder is fixed by the standard, so
 * two things here must be exactly as it says: the bits (sections 7.3 and
 * 9.2) and the way a macroblock is put together again from them (8.3 and
 * 8.5), which the encoder repeats for itself, because the next
 * macroblocks are predicted from what the decoder will have. How a
 * macroblock is analysed (which prediction, how the transform rounds) is
 * the encoder's own choice.
 *
 * A macroblock is 16 x 16 brightness samples (luma) and 8 x 8 for each of
 * the two colours (chroma: Cb, Cr). It is coded as 16 + 4 + 4 blocks of
 * 4 x 4 samples. */

#include "h264e.h"

#include <string.h>

#define NAL_SPS         0x67
#define NAL_PPS         0x68
#define NAL_KEY_SLICE   0x65    /* slice of an IDR picture */
#define NAL_SLICE       0x41    /* slice of any other picture, which later ones refer to */

#define MB_BITS_MAX     3200    /* the most bits of a macroblock (Annex A.3.1) */
#define LEVEL_MAX       2047    /* the largest quantised value the codes used here can carry */

/* The standard does not allow a stream whose way back from values to
 * samples leaves 16 bits at any step (8.5.12.2), and decoders that count
 * in 16 bits show other samples for one than those that do not. Every
 * number on that way is at most the sum of the block's scaled values, so
 * a block whose sum stays below RANGE_MAX is safe. Only a coarse
 * quantiser can go over it: from qp 42 on (qp / 6 of RANGE_K), where one
 * step is large, and there only for rare pictures; below, it cannot. */
#define RANGE_MAX       32700
#define RANGE_K         7

/* The encoder's own choices. Each can be set from outside, which the
 * check on a computer uses to compare values; the ones here are the best
 * of those it tried (docs/video.md). */

/* A macroblock of another picture is tried as an intra one too when it
 * differs from the last picture by more than this (sum of absolute luma
 * differences; 1 for each sample), and taken as one when that prediction
 * is closer by more than INTRA_BIAS. With 1536 and 256 the five clips of
 * the comparison needed 1.9 % more bits for the same closeness. */
#ifndef INTRA_TRY
#define INTRA_TRY       256
#endif
#ifndef INTRA_BIAS
#define INTRA_BIAS      0
#endif

/* A macroblock counts as "did not change" without a look at its values
 * if no 4 x 4 block of it differs from the last picture by more than
 * STILL_NUM / STILL_DEN times what is sure to quantise to zeros, and no
 * block's mean moved by enough to give a DC value. Up to 1 nothing is
 * lost by it; above 1 it also passes what the quantiser rounded off in
 * the picture before, which would otherwise go through the transform
 * only to be dropped as not worth its bits. With 3, a still scene took
 * 6,500 instructions a macroblock on the computer that checked it and
 * 12,100 with 1, and the clips came out as close to their sources. */
#ifndef STILL_NUM
#define STILL_NUM       3
#endif
#ifndef STILL_DEN
#define STILL_DEN       1
#endif

/* Rounding of the quantiser, as a part of one step: 1 / F_INTRA for
 * intra macroblocks, 1 / F_INTER for the others, where a smaller part
 * makes zero of more. */
#ifndef F_INTRA
#define F_INTRA         3
#endif
#ifndef F_INTER
#define F_INTER         6
#endif

/* A few lonely ones cost more bits than the eye gains from them: values
 * of an inter macroblock that are worth less than this (see worth())
 * are dropped, for a quarter of the luma, the whole luma, and a chroma
 * plane. */
#ifndef DROP_QUARTER
#define DROP_QUARTER    4
#endif
#ifndef DROP_LUMA
#define DROP_LUMA       6
#endif
#ifndef DROP_CHROMA
#define DROP_CHROMA     7
#endif

/* ---- Writing bits ------------------------------------------------------ */

typedef struct {
    uint8_t *out;
    size_t cap, len;
    uint32_t acc;       /* its lowest `nbits` bits wait for a whole byte */
    int nbits;
    int zeros;          /* zero bytes just written in a row */
    uint32_t count;     /* bits written in all */
    bool full;          /* a byte found no room */
} bits_t;

/* Inside a NAL unit, 00 00 followed by a byte of 3 or less is not allowed
 * (it would look like the start of the next unit); an extra 03 goes in
 * between, which every decoder takes out again. */
static void put_byte(bits_t *b, unsigned value)
{
    if (b->zeros >= 2 && value <= 3) {
        if (b->len < b->cap) {
            b->out[b->len++] = 3;
        } else {
            b->full = true;
        }
        b->zeros = 0;
    }
    if (b->len < b->cap) {
        b->out[b->len++] = (uint8_t)value;
    } else {
        b->full = true;
    }
    b->zeros = (value == 0) ? b->zeros + 1 : 0;
}

/* The lowest `count` bits of value, most significant first. count: 0 to 24. */
static void put_bits(bits_t *b, uint32_t value, int count)
{
    b->acc = (b->acc << count) | value;
    b->nbits += count;
    b->count += (uint32_t)count;
    while (b->nbits >= 8) {
        b->nbits -= 8;
        put_byte(b, (b->acc >> b->nbits) & 0xFFu);
    }
}

/* ue(v): an unsigned number in Exp-Golomb code. value: up to 65534. */
static void put_ue(bits_t *b, uint32_t value)
{
    uint32_t v = value + 1;
    int len = 0;
    for (uint32_t t = v; t != 0; t >>= 1) {
        len++;
    }
    put_bits(b, 0, len - 1);
    put_bits(b, v, len);
}

/* se(v): a signed one. */
static void put_se(bits_t *b, int value)
{
    put_ue(b, value > 0 ? (uint32_t)(2 * value - 1) : (uint32_t)(-2 * value));
}

/* rbsp_trailing_bits: a 1, then zeros up to the next whole byte. */
static void put_trailing(bits_t *b)
{
    put_bits(b, 1, 1);
    if (b->nbits != 0) {
        put_bits(b, 0, 8 - b->nbits);
    }
}

/* ---- Tables of the standard -------------------------------------------- */

/* Zig-zag scan of a 4 x 4 block (Table 8-13): the place, row * 4 + column,
 * of the n-th coefficient. */
static const uint8_t ZZ[16] = { 0, 1, 4, 8, 5, 2, 3, 6, 9, 12, 13, 10, 7, 11, 14, 15 };

/* The three kinds of place in a block, which are scaled differently: both
 * of row and column even, both odd, the rest. */
static const uint8_t CLASS[16] = { 0, 2, 0, 2, 2, 1, 2, 1, 0, 2, 0, 2, 2, 1, 2, 1 };

/* Quantising: multipliers by qp % 6 and kind of place. These are the
 * usual ones for the encoder's side; the standard fixes only V below. */
static const uint16_t MF[6][3] = {
    { 13107, 5243, 8066 }, { 11916, 4660, 7490 }, { 10082, 4194, 6554 },
    { 9362, 3647, 5825 },  { 8192, 3355, 5243 },  { 7282, 2893, 4559 },
};

/* Scaling back: normAdjust4x4 (8.5.9), by qp % 6 and kind of place. */
static const uint8_t V[6][3] = {
    { 10, 16, 13 }, { 11, 18, 14 }, { 13, 20, 16 }, { 14, 23, 18 }, { 16, 25, 20 }, { 18, 29, 23 },
};

/* The chroma quantiser for a luma quantiser of 30 and more (Table 8-15);
 * below 30 the two are the same. */
static const uint8_t QP_CHROMA[22] = {
    29, 30, 31, 32, 32, 33, 34, 34, 35, 35, 36, 36, 37, 37, 37, 38, 38, 38, 39, 39, 39, 39,
};

/* The luma blocks in the order in which they are coded: where each one is
 * in the macroblock (Figure 6-10). */
static const uint8_t BLK_X[16] = { 0, 4, 0, 4, 8, 12, 8, 12, 0, 4, 0, 4, 8, 12, 8, 12 };
static const uint8_t BLK_Y[16] = { 0, 0, 4, 4, 0, 0, 4, 4, 8, 8, 12, 12, 8, 8, 12, 12 };

/* coded_block_pattern of an inter macroblock for each code number
 * (Table 9-4, column Inter, 4:2:0). */
static const uint8_t CBP_INTER[48] = {
    0,  16, 1,  2,  4,  8,  32, 3,  5,  10, 12, 15, 47, 7,  11, 13, 14, 6,  9,  31, 35, 37, 42, 44,
    33, 34, 36, 40, 39, 43, 45, 46, 17, 18, 20, 24, 19, 21, 26, 28, 23, 27, 29, 30, 22, 25, 38, 41,
};

/* coeff_token (Table 9-5): length and bits by [table][TotalCoeff * 4 +
 * TrailingOnes]. The table is chosen by nC: 0 to 1, 2 to 3, 4 to 7, 8 and
 * more. */
static const uint8_t TOKEN_LEN[4][68] = {
    { 1,  0,  0,  0,  6,  2,  0,  0,  8,  6,  3,  0,  9,  8,  7,  5,  10, 9,  8,  6,  11, 10, 9,
      7,  13, 11, 10, 8,  13, 13, 11, 9,  13, 13, 13, 10, 14, 14, 13, 11, 14, 14, 14, 13, 15, 15,
      14, 14, 15, 15, 15, 14, 16, 15, 15, 15, 16, 16, 16, 15, 16, 16, 16, 16, 16, 16, 16, 16 },
    { 2,  0,  0,  0,  6,  2,  0,  0,  6,  5,  3,  0,  7,  6,  6,  4,  8,  6,  6,  4,  8,  7,  7,
      5,  9,  8,  8,  6,  11, 9,  9,  6,  11, 11, 11, 7,  12, 11, 11, 9,  12, 12, 12, 11, 12, 12,
      12, 11, 13, 13, 13, 12, 13, 13, 13, 13, 13, 14, 13, 13, 14, 14, 14, 13, 14, 14, 14, 14 },
    { 4,  0,  0,  0,  6,  4,  0,  0,  6,  5,  4,  0,  6,  5,  5,  4,  7,  5,  5,  4,  7,  5,  5,
      4,  7,  6,  6,  4,  7,  6,  6,  4,  8,  7,  7,  5,  8,  8,  7,  6,  9,  8,  8,  7,  9,  9,
      8,  8,  9,  9,  9,  8,  10, 9,  9,  9,  10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10 },
    { 6, 0, 0, 0, 6, 6, 0, 0, 6, 6, 6, 0, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6,
      6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6 },
};
static const uint8_t TOKEN_BITS[4][68] = {
    { 1,  0,  0,  0,  5,  1,  0,  0,  7,  4,  1,  0,  7,  6,  5,  3,  7,  6,  5,  3,  7,  6,  5,
      4,  15, 6,  5,  4,  11, 14, 5,  4,  8,  10, 13, 4,  15, 14, 9,  4,  11, 10, 13, 12, 15, 14,
      9,  12, 11, 10, 13, 8,  15, 1,  9,  12, 11, 14, 13, 8,  7,  10, 9,  12, 4,  6,  5,  8 },
    { 3,  0,  0,  0,  11, 2,  0,  0,  7,  7,  3,  0,  7,  10, 9,  5,  7,  6,  5,  4,  4,  6,  5,
      6,  7,  6,  5,  8,  15, 6,  5,  4,  11, 14, 13, 4,  15, 10, 9,  4,  11, 14, 13, 12, 8,  10,
      9,  8,  15, 14, 13, 12, 11, 10, 9,  12, 7,  11, 6,  8,  9,  8,  10, 1,  7,  6,  5,  4 },
    { 15, 0,  0,  0,  15, 14, 0,  0,  11, 15, 13, 0,  8,  12, 14, 12, 15, 10, 11, 11, 11, 8,  9,
      10, 9,  14, 13, 9,  8,  10, 9,  8,  15, 14, 13, 13, 11, 14, 10, 12, 15, 10, 13, 12, 11, 14,
      9,  12, 8,  10, 13, 8,  13, 7,  9,  12, 9,  12, 11, 10, 5,  8,  7,  6,  1,  4,  3,  2 },
    { 3,  0,  0,  0,  0,  1,  0,  0,  4,  5,  6,  0,  8,  9,  10, 11, 12, 13, 14, 15, 16, 17, 18,
      19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32, 33, 34, 35, 36, 37, 38, 39, 40, 41,
      42, 43, 44, 45, 46, 47, 48, 49, 50, 51, 52, 53, 54, 55, 56, 57, 58, 59, 60, 61, 62, 63 },
};

/* The same for the four chroma DC values of a macroblock (nC = -1). */
static const uint8_t TOKEN_DC_LEN[20] = { 2, 0, 0, 0, 6, 1, 0, 0, 6, 6, 3, 0, 6, 7, 7, 6, 6, 8, 8, 7 };
static const uint8_t TOKEN_DC_BITS[20] = { 1, 0, 0, 0, 7, 1, 0, 0, 4, 6, 1, 0, 3, 3, 2, 5, 2, 3, 2, 0 };

/* total_zeros (Tables 9-7 and 9-8) by [TotalCoeff - 1][total_zeros]. */
static const uint8_t ZEROS_LEN[15][16] = {
    { 1, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 9 }, { 3, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 6, 6, 6, 6 },
    { 4, 3, 3, 3, 4, 4, 3, 3, 4, 5, 5, 6, 5, 6 },       { 5, 3, 4, 4, 3, 3, 3, 4, 3, 4, 5, 5, 5 },
    { 4, 4, 4, 3, 3, 3, 3, 3, 4, 5, 4, 5 },             { 6, 5, 3, 3, 3, 3, 3, 3, 4, 3, 6 },
    { 6, 5, 3, 3, 3, 2, 3, 4, 3, 6 },                   { 6, 4, 5, 3, 2, 2, 3, 3, 6 },
    { 6, 6, 4, 2, 2, 3, 2, 5 },                         { 5, 5, 3, 2, 2, 2, 4 },
    { 4, 4, 3, 3, 1, 3 },                               { 4, 4, 2, 1, 3 },
    { 3, 3, 1, 2 },                                     { 2, 2, 1 },
    { 1, 1 },
};
static const uint8_t ZEROS_BITS[15][16] = {
    { 1, 3, 2, 3, 2, 3, 2, 3, 2, 3, 2, 3, 2, 3, 2, 1 }, { 7, 6, 5, 4, 3, 5, 4, 3, 2, 3, 2, 3, 2, 1, 0 },
    { 5, 7, 6, 5, 4, 3, 4, 3, 2, 3, 2, 1, 1, 0 },       { 3, 7, 5, 4, 6, 5, 4, 3, 3, 2, 2, 1, 0 },
    { 5, 4, 3, 7, 6, 5, 4, 3, 2, 1, 1, 0 },             { 1, 1, 7, 6, 5, 4, 3, 2, 1, 1, 0 },
    { 1, 1, 5, 4, 3, 3, 2, 1, 1, 0 },                   { 1, 1, 1, 3, 3, 2, 2, 1, 0 },
    { 1, 0, 1, 3, 2, 1, 1, 1 },                         { 1, 0, 1, 3, 2, 1, 1 },
    { 0, 1, 1, 2, 1, 3 },                               { 0, 1, 1, 1, 1 },
    { 0, 1, 1, 1 },                                     { 0, 1, 1 },
    { 0, 1 },
};

/* total_zeros of the chroma DC values (Table 9-9a). */
static const uint8_t ZEROS_DC_LEN[3][4] = { { 1, 2, 3, 3 }, { 1, 2, 2, 0 }, { 1, 1, 0, 0 } };
static const uint8_t ZEROS_DC_BITS[3][4] = { { 1, 1, 1, 0 }, { 1, 1, 0, 0 }, { 1, 0, 0, 0 } };

/* run_before (Table 9-10) by [zeros left, 7 for more, - 1][run_before]. */
static const uint8_t RUN_LEN[7][15] = {
    { 1, 1 },             { 1, 2, 2 },          { 2, 2, 2, 2 },
    { 2, 2, 2, 3, 3 },    { 2, 2, 3, 3, 3, 3 }, { 2, 3, 3, 3, 3, 3, 3 },
    { 3, 3, 3, 3, 3, 3, 3, 4, 5, 6, 7, 8, 9, 10, 11 },
};
static const uint8_t RUN_BITS[7][15] = {
    { 1, 0 },             { 1, 1, 0 },          { 3, 2, 1, 0 },
    { 3, 2, 1, 1, 0 },    { 3, 2, 3, 2, 1, 0 }, { 3, 0, 1, 3, 2, 5, 4 },
    { 7, 6, 5, 4, 3, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1 },
};

/* ---- The encoder's state ----------------------------------------------- */

/* Everything about one quantiser value that a macroblock needs. */
typedef struct {
    int32_t mf[3];          /* quantising: multiplier by kind of place */
    int32_t scale[3];       /* scaling back: V << (qp / 6) */
    int32_t dc_scale;       /* LevelScale4x4(qp % 6, 0, 0), for the DC values */
    int32_t qbits;          /* 15 + qp / 6 */
    int32_t k;              /* qp / 6 */
    int32_t f_intra;        /* rounding of the quantiser: a part of a step (F_INTRA) ... */
    int32_t f_inter;        /* ... and a smaller part (F_INTER), which makes zero of more */
    int32_t dead_intra[3];  /* a value of at most this, by kind of place, becomes zero ... */
    int32_t dead_inter[3];  /* ... with f_intra and with f_inter */
    int32_t zero_sad;       /* a 4 x 4 block of differences that sum to this or less
                               quantises to nothing but zeros (with f_inter) */
    int32_t zero_mean;      /* a DC value of a luma block of at most this becomes zero */
    int32_t zero_dc;        /* the same for the DC values of an 8 x 8 chroma plane */
    int32_t still_sad;      /* a block that differs by this or less counts as unchanged (STILL_NUM) */
} quant_t;

/* What a macroblock looked like when it was last sent, for an encoder
 * without the last picture: the sums of its four luma quarters and of its
 * two colour planes, and a checksum of all its samples. */
typedef struct {
    uint16_t sum[6];
    uint32_t check;
} mb_sig_t;

/* The samples next to a macroblock that it can be predicted from. */
typedef struct {
    uint8_t top[3][16];     /* the line above: luma, Cb, Cr (8 samples for those) */
    uint8_t left[3][16];    /* the column to the left */
    uint8_t corner[3];      /* the sample above the left column */
    bool has_top, has_left, has_corner;
} edge_t;

typedef enum { MB_SKIP, MB_INTER, MB_INTRA, MB_PLAIN } kind_t;

struct h264e {
    h264e_config_t cfg;
    uint16_t mb_cols, mb_rows;
    uint8_t qp;                 /* of the picture being written, or of the next one */
    uint8_t frame_num;
    uint8_t idr_id;             /* idr_pic_id of the last key picture that was written whole ... */
    uint8_t idr_now;            /* ... and of the one being written */
    bool started;               /* the decoder has a picture that the next one can build on */
    bool open;                  /* between h264e_begin() and h264e_end() */
    bool key;                   /* the picture being written is a key picture */
    uint16_t row;               /* macroblock rows written */
    uint32_t skip_run;          /* macroblocks skipped since the last one written */
    bits_t bits;
    quant_t qy, qc;
    h264e_picture_t pic;

    /* For the codes, which depend on how many values the blocks to the
     * left and above had (nC, 9.2.1). For each macroblock across: its
     * lowest row of blocks, 4 luma, 2 Cb, 2 Cr. And the right column of
     * the macroblock to the left, in the same order. */
    uint8_t *top_nc;
    uint8_t left_nc[8];

    /* With `reference`: the last picture as the decoder has it. It is
     * replaced macroblock by macroblock while the next one is written. */
    uint8_t *frame[3];

    /* Without: the lowest line of the row above, the right column of the
     * macroblock to the left and the sample between them, each of use
     * only where the flag says that its macroblock was an intra one in
     * this picture; and what was last sent of each macroblock. */
    uint8_t *line[3];
    uint8_t *top_intra;
    uint8_t left_px[3][16];
    uint8_t corner_px[3];
    bool left_intra, corner_intra;
    mb_sig_t *shown;

    /* The macroblock at hand. */
    uint8_t src[384];           /* its samples: 256 luma, 64 Cb, 64 Cr */
    uint8_t pred[384];          /* an intra prediction, in the same order */
    int16_t lev[24][16];        /* quantised values of the 16 luma and 2 x 4 chroma blocks,
                                   in zig-zag order */
    int16_t dc_y[16];           /* of the luma DC values of an intra macroblock, in zig-zag order */
    int16_t dc_c[2][4];         /* of the chroma DC values */
    uint8_t cnt[24];            /* values that are not zero in each block of lev */
};

/* The size promised in h264e.h, with room to put it at an address that
 * suits it. */
typedef char state_fits[sizeof(struct h264e) + 16 <= H264E_STATE_BYTES ? 1 : -1];

#ifdef H264E_PROBE
/* For the check on a computer: called for every macroblock that is not
 * skipped, with the samples a decoder will have for it. */
void H264E_PROBE(const h264e_t *enc, int mb_x, int mb_y, const uint8_t *y, int y_stride, const uint8_t *cb,
                 const uint8_t *cr, int c_stride);
#endif

#ifdef H264E_COVER
/* For the same check: called with every entry of a code table that is
 * used, so that the check can say which ones a decoder has confirmed. */
void H264E_COVER(int table, int a, int b);
#define COVER(table, a, b)  H264E_COVER(table, a, b)
#else
#define COVER(table, a, b)
#endif
enum { COVER_TOKEN, COVER_TOKEN_DC = 4, COVER_ZEROS, COVER_ZEROS_DC, COVER_RUN, COVER_LEVEL, COVER_MB, COVER_CBP };

/* ---- Quantiser --------------------------------------------------------- */

static void set_quant(quant_t *q, int qp)
{
    int m = qp % 6, k = qp / 6;
    q->k = k;
    q->qbits = 15 + k;
    for (int c = 0; c < 3; c++) {
        q->mf[c] = MF[m][c];
        q->scale[c] = (int32_t)V[m][c] << k;
    }
    q->dc_scale = 16 * V[m][0];
    q->f_intra = ((int32_t)1 << q->qbits) / F_INTRA;
    q->f_inter = ((int32_t)1 << q->qbits) / F_INTER;
    for (int c = 0; c < 3; c++) {
        q->dead_intra[c] = (((int32_t)1 << q->qbits) - q->f_intra - 1) / q->mf[c];
        q->dead_inter[c] = (((int32_t)1 << q->qbits) - q->f_inter - 1) / q->mf[c];
    }
    /* A value becomes zero if value * mf + f_inter < 1 << qbits. A sum of
     * 16 differences reaches a value at most 1, 4 and 2 times its size
     * for the three kinds of place. */
    int32_t room = ((int32_t)1 << q->qbits) - q->f_inter - 1;
    int32_t a = room / q->mf[0], b = room / (4 * q->mf[1]), c = room / (2 * q->mf[2]);
    q->zero_sad = a < b ? (a < c ? a : c) : (b < c ? b : c);
    q->zero_mean = a;
    q->still_sad = q->zero_sad * STILL_NUM / STILL_DEN;
    /* The chroma DC values are quantised with half the step (8.5.11.1). */
    q->zero_dc = (2 * room + 1) / q->mf[0];
}

/* Would every value of a block from place `first` on become zero? Most
 * blocks of a picture that hardly changed are like that, and this tells
 * without a multiplication. dead: quant_t.dead_intra or dead_inter. */
static bool all_zero(const int32_t y[16], const int32_t dead[3], int first)
{
    for (int i = first; i < 16; i++) {
        int32_t limit = dead[CLASS[i]];
        if (y[i] > limit || y[i] < -limit) {
            return false;
        }
    }
    return true;
}

static int quant(int32_t value, int32_t mf, int32_t f, int32_t qbits)
{
    int32_t a = value < 0 ? -value : value;
    int32_t level = (a * mf + f) >> qbits;
    if (level > LEVEL_MAX) {
        level = LEVEL_MAX;
    }
    return (int)(value < 0 ? -level : level);
}

/* ---- Transforms -------------------------------------------------------- */

/* The differences between two 4 x 4 blocks, transformed (the encoder's
 * side of 8.5.12). */
static void forward4(const uint8_t *s, int s_stride, const uint8_t *p, int p_stride, int32_t y[16])
{
    int32_t t[16];
    for (int i = 0; i < 4; i++) {
        int32_t d0 = s[0] - p[0], d1 = s[1] - p[1], d2 = s[2] - p[2], d3 = s[3] - p[3];
        int32_t a = d0 + d3, b = d1 + d2, c = d1 - d2, e = d0 - d3;
        t[i * 4 + 0] = a + b;
        t[i * 4 + 1] = 2 * e + c;
        t[i * 4 + 2] = a - b;
        t[i * 4 + 3] = e - 2 * c;
        s += s_stride;
        p += p_stride;
    }
    for (int j = 0; j < 4; j++) {
        int32_t a = t[j] + t[12 + j], b = t[4 + j] + t[8 + j], c = t[4 + j] - t[8 + j], e = t[j] - t[12 + j];
        y[j] = a + b;
        y[4 + j] = 2 * e + c;
        y[8 + j] = a - b;
        y[12 + j] = e - 2 * c;
    }
}

static uint8_t clip255(int32_t v)
{
    return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
}

/* Scaled values back to differences, added to the prediction (8.5.12.2
 * and 8.5.14): rows first, then columns, as the standard has it. */
static void inverse4_add(uint8_t *dst, int d_stride, const uint8_t *p, int p_stride, int32_t d[16])
{
    for (int i = 0; i < 4; i++) {
        int32_t *r = d + i * 4;
        int32_t e0 = r[0] + r[2], e1 = r[0] - r[2], e2 = (r[1] >> 1) - r[3], e3 = r[1] + (r[3] >> 1);
        r[0] = e0 + e3;
        r[1] = e1 + e2;
        r[2] = e1 - e2;
        r[3] = e0 - e3;
    }
    for (int j = 0; j < 4; j++) {
        int32_t g0 = d[j] + d[8 + j], g1 = d[j] - d[8 + j];
        int32_t g2 = (d[4 + j] >> 1) - d[12 + j], g3 = d[4 + j] + (d[12 + j] >> 1);
        dst[j] = clip255(p[j] + ((g0 + g3 + 32) >> 6));
        dst[d_stride + j] = clip255(p[p_stride + j] + ((g1 + g2 + 32) >> 6));
        dst[2 * d_stride + j] = clip255(p[2 * p_stride + j] + ((g1 - g2 + 32) >> 6));
        dst[3 * d_stride + j] = clip255(p[3 * p_stride + j] + ((g0 - g3 + 32) >> 6));
    }
}

/* The same for a block whose only value is its DC one: every sample moves
 * by the same amount. */
static void dc_add(uint8_t *dst, int d_stride, const uint8_t *p, int p_stride, int32_t dc)
{
    int32_t r = (dc + 32) >> 6;
    if (r == 0) {
        for (int i = 0; dst != p && i < 4; i++) {
            memcpy(dst + i * d_stride, p + i * p_stride, 4);
        }
        return;
    }
    for (int i = 0; i < 4; i++) {
        for (int j = 0; j < 4; j++) {
            dst[j] = clip255(p[j] + r);
        }
        dst += d_stride;
        p += p_stride;
    }
}

/* The 4 x 4 transform of the luma DC values of an intra macroblock, which
 * is its own inverse but for a factor (8.5.10). */
static void hadamard4(int32_t d[16])
{
    for (int i = 0; i < 4; i++) {
        int32_t *r = d + i * 4;
        int32_t a = r[0] + r[3], b = r[1] + r[2], c = r[1] - r[2], e = r[0] - r[3];
        r[0] = a + b;
        r[1] = e + c;
        r[2] = a - b;
        r[3] = e - c;
    }
    for (int j = 0; j < 4; j++) {
        int32_t a = d[j] + d[12 + j], b = d[4 + j] + d[8 + j], c = d[4 + j] - d[8 + j], e = d[j] - d[12 + j];
        d[j] = a + b;
        d[4 + j] = e + c;
        d[8 + j] = a - b;
        d[12 + j] = e - c;
    }
}

/* The 2 x 2 one of the chroma DC values (8.5.11.1). */
static void hadamard2(int32_t d[4])
{
    int32_t a = d[0] + d[1], b = d[0] - d[1], c = d[2] + d[3], e = d[2] - d[3];
    d[0] = a + c;
    d[1] = b + e;
    d[2] = a - c;
    d[3] = b - e;
}

/* ---- Codes for a block of values (CAVLC, 9.2) -------------------------- */

/*
 * residual_block_cavlc: write `n` quantised values, given in the order of
 * the scan. nc: the count the blocks to the left and above had (nC), or
 * -1 for the chroma DC values. Returns how many values are not zero.
 */
static int put_block(bits_t *b, const int16_t *lv, int n, int nc)
{
    int at[16], total = 0, ones = 0;
    for (int i = 0; i < n; i++) {
        if (lv[i] != 0) {
            at[total++] = i;
        }
    }
    /* TrailingOnes: up to three values of 1 or -1 at the end. */
    while (ones < 3 && ones < total && (lv[at[total - 1 - ones]] == 1 || lv[at[total - 1 - ones]] == -1)) {
        ones++;
    }
    if (nc < 0) {
        put_bits(b, TOKEN_DC_BITS[total * 4 + ones], TOKEN_DC_LEN[total * 4 + ones]);
        COVER(COVER_TOKEN_DC, total, ones);
    } else {
        int t = nc < 2 ? 0 : nc < 4 ? 1 : nc < 8 ? 2 : 3;
        put_bits(b, TOKEN_BITS[t][total * 4 + ones], TOKEN_LEN[t][total * 4 + ones]);
        COVER(COVER_TOKEN + t, total, ones);
    }
    if (total == 0) {
        return 0;
    }
    for (int i = 0; i < ones; i++) {
        put_bits(b, lv[at[total - 1 - i]] < 0 ? 1u : 0u, 1);        /* trailing_ones_sign_flag */
    }
    /* The other values, from the last one to the first (9.2.2.1). */
    int suffix_len = (total > 10 && ones < 3) ? 1 : 0;
    for (int i = total - 1 - ones; i >= 0; i--) {
        int level = lv[at[i]];
        int mag = level < 0 ? -level : level;
        int code = 2 * mag - 2 + (level < 0 ? 1 : 0);               /* levelCode */
        if (i == total - 1 - ones && ones < 3) {
            code -= 2;          /* this one cannot be 1 or -1 */
        }
        if (suffix_len == 0) {
            if (code < 14) {
                put_bits(b, 1, code + 1);                           /* level_prefix */
                COVER(COVER_LEVEL, 0, code);
            } else if (code < 30) {
                put_bits(b, 1, 15);
                put_bits(b, (uint32_t)(code - 14), 4);              /* level_suffix */
                COVER(COVER_LEVEL, 0, 14);
            } else {
                put_bits(b, 1, 16);
                put_bits(b, (uint32_t)(code - 30), 12);
                COVER(COVER_LEVEL, 0, 15);
            }
        } else if ((code >> suffix_len) < 15) {
            put_bits(b, 1, (code >> suffix_len) + 1);
            put_bits(b, (uint32_t)code & ((1u << suffix_len) - 1u), suffix_len);
            COVER(COVER_LEVEL, suffix_len, code >> suffix_len);
        } else {
            put_bits(b, 1, 16);
            put_bits(b, (uint32_t)(code - (15 << suffix_len)), 12);
            COVER(COVER_LEVEL, suffix_len, 15);
        }
        if (suffix_len == 0) {
            suffix_len = 1;
        }
        if (mag > (3 << (suffix_len - 1)) && suffix_len < 6) {
            suffix_len++;
        }
    }
    /* Where the zeros are: how many before the last value, then how many
     * directly before each value, from the last one down. */
    if (total < n) {
        int zeros = at[total - 1] + 1 - total;
        if (nc < 0) {
            put_bits(b, ZEROS_DC_BITS[total - 1][zeros], ZEROS_DC_LEN[total - 1][zeros]);
            COVER(COVER_ZEROS_DC, total, zeros);
        } else {
            put_bits(b, ZEROS_BITS[total - 1][zeros], ZEROS_LEN[total - 1][zeros]);
            COVER(COVER_ZEROS, total, zeros);
        }
        for (int i = total - 1; i > 0 && zeros > 0; i--) {
            int run = at[i] - at[i - 1] - 1;
            int t = (zeros > 7 ? 7 : zeros) - 1;
            put_bits(b, RUN_BITS[t][run], RUN_LEN[t][run]);
            COVER(COVER_RUN, t, run);
            zeros -= run;
        }
    }
    return total;
}

/* nC of a block from the counts to its left (a) and above (b), where
 * there is a block (9.2.1). */
static int context(int a, int b, bool has_a, bool has_b)
{
    return has_a && has_b ? (a + b + 1) >> 1 : has_a ? a : has_b ? b : 0;
}

/* ---- The samples of a macroblock --------------------------------------- */

/* Copy one macroblock out of `lines` lines of YUYV: 256 luma samples,
 * then 64 Cb, then 64 Cr. The source has colour on every line and H.264
 * wants it on every second one, so each colour sample is the mean of two
 * lines. Below the last line, that line is repeated. */
static void load_mb(uint8_t *mb, const uint8_t *strip, int width, int lines, int mb_x)
{
    size_t line_bytes = (size_t)width * 2;
    const uint8_t *corner = strip + (size_t)mb_x * 32;
    uint8_t *cb = mb + 256, *cr = mb + 320;

    for (int r = 0; r < 16; r++) {
        const uint8_t *line = corner + (size_t)(r < lines ? r : lines - 1) * line_bytes;
        for (int c = 0; c < 16; c++) {
            *mb++ = line[c * 2];
        }
    }
    for (int r = 0; r < 16; r += 2) {
        const uint8_t *upper = corner + (size_t)(r < lines ? r : lines - 1) * line_bytes;
        const uint8_t *lower = corner + (size_t)(r + 1 < lines ? r + 1 : lines - 1) * line_bytes;
        for (int c = 0; c < 8; c++) {
            *cb++ = (uint8_t)((upper[c * 4 + 1] + lower[c * 4 + 1] + 1) >> 1);
            *cr++ = (uint8_t)((upper[c * 4 + 3] + lower[c * 4 + 3] + 1) >> 1);
        }
    }
}

static void signature(const uint8_t *mb, bool exact, mb_sig_t *sig)
{
    memset(sig, 0, sizeof(*sig));
    if (exact) {
        uint32_t check = 2166136261u;           /* FNV-1a */
        for (int i = 0; i < 384; i++) {
            check = (check ^ mb[i]) * 16777619u;
        }
        sig->check = check;
    }
    for (int r = 0; r < 16; r++) {
        for (int c = 0; c < 16; c++) {
            sig->sum[(r >> 3) * 2 + (c >> 3)] = (uint16_t)(sig->sum[(r >> 3) * 2 + (c >> 3)] + *mb++);
        }
    }
    for (int i = 0; i < 64; i++) {
        sig->sum[4] = (uint16_t)(sig->sum[4] + mb[i]);
        sig->sum[5] = (uint16_t)(sig->sum[5] + mb[64 + i]);
    }
}

/* limit: how far a sum (of 64 samples) may be off; 0: any difference counts. */
static bool changed(const mb_sig_t *now, const mb_sig_t *shown, unsigned limit)
{
    if (limit == 0) {
        return now->check != shown->check || memcmp(now->sum, shown->sum, sizeof(now->sum)) != 0;
    }
    for (int i = 0; i < 6; i++) {
        unsigned a = now->sum[i], b = shown->sum[i];
        if ((a > b ? a - b : b - a) > limit) {
            return true;
        }
    }
    return false;
}

/* How far a square of `size` samples (16 or 8) is from a picture, for
 * each of its 4 x 4 blocks, row by row: in `each` the sum of the
 * absolute differences, in `mean` the sum of the differences as they are
 * (which is the block's DC value before it is quantised). Returns the
 * largest of `each`, and their sum in *all. */
static unsigned sad_blocks(const uint8_t *s, const uint8_t *r, int r_stride, int size, uint16_t *each, int16_t *mean,
                           unsigned *all)
{
    int blocks = size / 4;
    unsigned most = 0, total = 0;
    for (int by = 0; by < blocks; by++) {
        for (int bx = 0; bx < blocks; bx++) {
            const uint8_t *sp = s + bx * 4, *rp = r + bx * 4;
            int plain = 0;
            unsigned absolute = 0;
            for (int y = 0; y < 4; y++) {
                int d0 = sp[0] - rp[0], d1 = sp[1] - rp[1], d2 = sp[2] - rp[2], d3 = sp[3] - rp[3];
                plain += d0 + d1 + d2 + d3;
                absolute += (unsigned)((d0 < 0 ? -d0 : d0) + (d1 < 0 ? -d1 : d1) + (d2 < 0 ? -d2 : d2) +
                                       (d3 < 0 ? -d3 : d3));
                sp += size;
                rp += r_stride;
            }
            each[by * blocks + bx] = (uint16_t)absolute;
            mean[by * blocks + bx] = (int16_t)plain;
            total += absolute;
            if (absolute > most) {
                most = absolute;
            }
        }
        s += 4 * size;
        r += 4 * r_stride;
    }
    *all = total;
    return most;
}

/* Did a square not change, as far as can be told without its values?
 * See STILL_NUM. For chroma (`size` 8) the means of its four blocks are
 * what the 2 x 2 transform of the DC values starts from. */
static bool still(const quant_t *q, int size, unsigned most, const int16_t *mean)
{
    if ((int32_t)most > q->still_sad) {
        return false;
    }
    if (size == 16) {
        for (int i = 0; i < 16; i++) {
            if (mean[i] > q->zero_mean || mean[i] < -q->zero_mean) {
                return false;
            }
        }
        return true;
    }
    int32_t dc[4] = { mean[0], mean[1], mean[2], mean[3] };
    hadamard2(dc);
    for (int i = 0; i < 4; i++) {
        if (dc[i] > q->zero_dc || dc[i] < -q->zero_dc) {
            return false;
        }
    }
    return true;
}

/* ---- Intra prediction (8.3.3 and 8.3.4) -------------------------------- */

enum { LUMA_V, LUMA_H, LUMA_DC, LUMA_PLANE };           /* Intra16x16PredMode */
enum { CHROMA_DC, CHROMA_H, CHROMA_V, CHROMA_PLANE };   /* intra_chroma_pred_mode */

/* The three numbers of a plane through the samples above and to the
 * left, for a square of `size` samples (16 luma, 8 chroma): the sample at
 * (x, y) is (a + b * (x - size / 2 + 1) + c * (y - size / 2 + 1) + 16) >> 5. */
static void plane_numbers(int size, const uint8_t *top, const uint8_t *left, int corner, int *a, int *b, int *c)
{
    int half = size / 2, h = 0, v = 0;
    for (int i = 0; i < half; i++) {
        h += (i + 1) * (top[half + i] - (i == half - 1 ? corner : top[half - 2 - i]));
        v += (i + 1) * (left[half + i] - (i == half - 1 ? corner : left[half - 2 - i]));
    }
    *a = 16 * (left[size - 1] + top[size - 1]);
    *b = ((size == 16 ? 5 : 34) * h + 32) >> 6;
    *c = ((size == 16 ? 5 : 34) * v + 32) >> 6;
}

/* A plane through the samples above and to the left: for a square of
 * `size` samples (16 luma, 8 chroma). */
static void pred_plane(uint8_t *dst, int size, const uint8_t *top, const uint8_t *left, int corner)
{
    int half = size / 2, a, b, c;
    plane_numbers(size, top, left, corner, &a, &b, &c);
    for (int y = 0; y < size; y++) {
        for (int x = 0; x < size; x++) {
            *dst++ = clip255((a + b * (x - (half - 1)) + c * (y - (half - 1)) + 16) >> 5);
        }
    }
}

/* The one value of the luma prediction "DC": the mean of the neighbours. */
static int luma_dc(const edge_t *g)
{
    int sum = 0;
    for (int i = 0; i < 16; i++) {
        sum += (g->has_top ? g->top[0][i] : 0) + (g->has_left ? g->left[0][i] : 0);
    }
    return g->has_top && g->has_left ? (sum + 16) >> 5 : g->has_top || g->has_left ? (sum + 8) >> 4 : 128;
}

/* The four values of the chroma prediction "DC", one for each quarter:
 * top left, top right, bottom left, bottom right. The two on the diagonal
 * use both sides; the one at the top right prefers the line above, the
 * one at the bottom left the column to the left. */
static void chroma_dc(const edge_t *g, int plane, int v[4])
{
    const uint8_t *top = g->top[plane], *left = g->left[plane];
    int t0 = top[0] + top[1] + top[2] + top[3], t1 = top[4] + top[5] + top[6] + top[7];
    int l0 = left[0] + left[1] + left[2] + left[3], l1 = left[4] + left[5] + left[6] + left[7];
    v[0] = v[1] = v[2] = v[3] = 128;
    if (g->has_top && g->has_left) {
        v[0] = (t0 + l0 + 4) >> 3;
        v[3] = (t1 + l1 + 4) >> 3;
    } else if (g->has_top) {
        v[0] = (t0 + 2) >> 2;
        v[3] = (t1 + 2) >> 2;
    } else if (g->has_left) {
        v[0] = (l0 + 2) >> 2;
        v[3] = (l1 + 2) >> 2;
    }
    if (g->has_top) {
        v[1] = (t1 + 2) >> 2;
    } else if (g->has_left) {
        v[1] = (l0 + 2) >> 2;
    }
    if (g->has_left) {
        v[2] = (l1 + 2) >> 2;
    } else if (g->has_top) {
        v[2] = (t0 + 2) >> 2;
    }
}

/* The luma prediction of a macroblock, 16 rows of 16. */
static void pred_luma(uint8_t *dst, int mode, const edge_t *g)
{
    const uint8_t *top = g->top[0], *left = g->left[0];
    if (mode == LUMA_V) {
        for (int y = 0; y < 16; y++) {
            memcpy(dst + y * 16, top, 16);
        }
    } else if (mode == LUMA_H) {
        for (int y = 0; y < 16; y++) {
            memset(dst + y * 16, left[y], 16);
        }
    } else if (mode == LUMA_DC) {
        memset(dst, luma_dc(g), 256);
    } else {
        pred_plane(dst, 16, top, left, g->corner[0]);
    }
}

/* The prediction of one chroma plane, 8 rows of 8. plane: 1 or 2. */
static void pred_chroma(uint8_t *dst, int mode, const edge_t *g, int plane)
{
    const uint8_t *top = g->top[plane], *left = g->left[plane];
    if (mode == CHROMA_V) {
        for (int y = 0; y < 8; y++) {
            memcpy(dst + y * 8, top, 8);
        }
    } else if (mode == CHROMA_H) {
        for (int y = 0; y < 8; y++) {
            memset(dst + y * 8, left[y], 8);
        }
    } else if (mode == CHROMA_PLANE) {
        pred_plane(dst, 8, top, left, g->corner[plane]);
    } else {
        int v[4];
        chroma_dc(g, plane, v);
        for (int y = 0; y < 8; y++) {
            memset(dst + y * 8, v[(y >> 2) * 2], 4);
            memset(dst + y * 8 + 4, v[(y >> 2) * 2 + 1], 4);
        }
    }
}

static int absolute(int v)
{
    return v < 0 ? -v : v;
}

/* The best of the luma predictions that the neighbours allow, by the sum
 * of absolute differences. All four are measured in one pass over the
 * samples, on every second line, which is enough to choose by; only the
 * best one is then made, in e->pred. Returns the mode, and in *cost its
 * sum as it would be over all lines. */
static int choose_luma(h264e_t *e, const edge_t *g, unsigned *cost)
{
    const uint8_t *top = g->top[0], *left = g->left[0];
    const bool can[4] = { g->has_top, g->has_left, true, g->has_corner };
    unsigned sum[4] = { 0, 0, 0, 0 };
    int dc = luma_dc(g), a = 0, b = 0, c = 0;
    if (g->has_corner) {
        plane_numbers(16, top, left, g->corner[0], &a, &b, &c);
    }
    for (int y = 0; y < 16; y += 2) {
        const uint8_t *s = e->src + y * 16;
        int l = left[y], p = a + c * (y - 7) - 7 * b + 16;
        for (int x = 0; x < 16; x++) {
            int v = s[x];
            sum[LUMA_V] += (unsigned)absolute(v - top[x]);
            sum[LUMA_H] += (unsigned)absolute(v - l);
            sum[LUMA_DC] += (unsigned)absolute(v - dc);
            sum[LUMA_PLANE] += (unsigned)absolute(v - clip255(p >> 5));
            p += b;
        }
    }
    int best = LUMA_DC;
    for (int mode = 0; mode < 4; mode++) {
        if (can[mode] && sum[mode] < sum[best]) {
            best = mode;
        }
    }
    pred_luma(e->pred, best, g);
    *cost = sum[best] * 2;
    return best;
}

/* The same for the two chroma planes, which share one mode, on all of
 * their lines. */
static int choose_chroma(h264e_t *e, const edge_t *g)
{
    const bool can[4] = { true, g->has_left, g->has_top, g->has_corner };
    unsigned sum[4] = { 0, 0, 0, 0 };
    for (int plane = 1; plane <= 2; plane++) {
        const uint8_t *top = g->top[plane], *left = g->left[plane];
        int dc[4], a = 0, b = 0, c = 0;
        chroma_dc(g, plane, dc);
        if (g->has_corner) {
            plane_numbers(8, top, left, g->corner[plane], &a, &b, &c);
        }
        for (int y = 0; y < 8; y++) {
            const uint8_t *s = e->src + 192 + plane * 64 + y * 8;
            int l = left[y], p = a + c * (y - 3) - 3 * b + 16;
            for (int x = 0; x < 8; x++) {
                int v = s[x];
                sum[CHROMA_DC] += (unsigned)absolute(v - dc[(y >> 2) * 2 + (x >> 2)]);
                sum[CHROMA_H] += (unsigned)absolute(v - l);
                sum[CHROMA_V] += (unsigned)absolute(v - top[x]);
                sum[CHROMA_PLANE] += (unsigned)absolute(v - clip255(p >> 5));
                p += b;
            }
        }
    }
    int best = CHROMA_DC;
    for (int mode = 0; mode < 4; mode++) {
        if (can[mode] && sum[mode] < sum[best]) {
            best = mode;
        }
    }
    pred_chroma(e->pred + 256, best, g, 1);
    pred_chroma(e->pred + 320, best, g, 2);
    return best;
}

/* What the macroblock at mb_x of the row being written can be predicted
 * from. dst: where it lies in the kept picture, if there is one. */
static void edges(const h264e_t *e, int mb_x, uint8_t *const dst[3], const int stride[3], edge_t *g)
{
    /* Where there is no neighbour the samples are never used for a
     * prediction, but the choice between predictions reads them. */
    memset(g, 128, sizeof(*g));
    if (e->cfg.reference) {
        /* Every neighbour in the picture will do: the decoder has it. */
        g->has_top = e->row > 0;
        g->has_left = mb_x > 0;
        g->has_corner = g->has_top && g->has_left;
        for (int c = 0; c < 3; c++) {
            int size = c == 0 ? 16 : 8;
            if (g->has_top) {
                memcpy(g->top[c], dst[c] - stride[c], (size_t)size);
            }
            for (int y = 0; g->has_left && y < size; y++) {
                g->left[c][y] = dst[c][y * stride[c] - 1];
            }
            if (g->has_corner) {
                g->corner[c] = dst[c][-stride[c] - 1];
            }
        }
    } else {
        /* Only neighbours that were intra macroblocks in this picture
         * (constrained_intra_pred_flag): of the others the encoder does
         * not know what the decoder has. */
        g->has_top = e->row > 0 && e->top_intra[mb_x] != 0;
        g->has_left = mb_x > 0 && e->left_intra;
        g->has_corner = g->has_top && g->has_left && e->corner_intra;
        for (int c = 0; c < 3; c++) {
            int size = c == 0 ? 16 : 8;
            memcpy(g->top[c], e->line[c] + mb_x * size, (size_t)size);
            memcpy(g->left[c], e->left_px[c], (size_t)size);
            g->corner[c] = e->corner_px[c];
        }
    }
}

/* ---- Values of a macroblock -------------------------------------------- */

/* Keep a luma block in the range the standard allows (RANGE_MAX): while
 * the sum of its scaled values is over it, the largest of them loses one
 * step. first: the first value that belongs to the block alone. fixed:
 * what the block has besides, the scaled DC value of an intra block.
 * Returns how many values are left. */
static int keep_in_range(int16_t *lv, int first, int32_t fixed, const quant_t *q)
{
    for (;;) {
        int32_t sum = fixed < 0 ? -fixed : fixed, most = 0;
        int at = -1, n = 0;
        for (int i = first; i < 16; i++) {
            if (lv[i] != 0) {
                int32_t v = (lv[i] < 0 ? -lv[i] : lv[i]) * q->scale[CLASS[ZZ[i]]];
                sum += v;
                n++;
                if (v > most) {
                    most = v;
                    at = i;
                }
            }
        }
        if (sum <= RANGE_MAX || at < 0) {
            return n;
        }
        lv[at] = (int16_t)(lv[at] > 0 ? lv[at] - 1 : lv[at] + 1);
    }
}

/* The luma DC values of an intra macroblock as the decoder scales them
 * back (8.5.10), for each block, row by row. */
static void luma_dc_back(const h264e_t *e, int32_t dc[16])
{
    const quant_t *q = &e->qy;
    for (int i = 0; i < 16; i++) {
        dc[ZZ[i]] = e->dc_y[i];
    }
    hadamard4(dc);
    for (int i = 0; i < 16; i++) {
        dc[i] = q->k >= 6 ? dc[i] * q->dc_scale * ((int32_t)1 << (q->k - 6))
                          : (dc[i] * q->dc_scale + ((int32_t)1 << (5 - q->k))) >> (6 - q->k);
    }
}

/* An intra macroblock's luma: the DC values of its 16 blocks go through a
 * transform of their own (e->dc_y), the others stay with their block
 * (e->lev[blk][1..15]). Returns true if any of those others is not zero. */
static bool luma_intra(h264e_t *e)
{
    const quant_t *q = &e->qy;
    int32_t dc[16];
    bool any = false;
    for (int blk = 0; blk < 16; blk++) {
        int32_t y[16];
        int16_t *lv = e->lev[blk];
        int n = 0;
        forward4(e->src + BLK_Y[blk] * 16 + BLK_X[blk], 16, e->pred + BLK_Y[blk] * 16 + BLK_X[blk], 16, y);
        dc[BLK_Y[blk] + BLK_X[blk] / 4] = y[0];
        if (all_zero(y, q->dead_intra, 1)) {
            memset(lv, 0, 16 * sizeof(lv[0]));
        } else {
            lv[0] = 0;
            for (int i = 1; i < 16; i++) {
                lv[i] = (int16_t)quant(y[ZZ[i]], q->mf[CLASS[ZZ[i]]], q->f_intra, q->qbits);
                n += lv[i] != 0;
            }
        }
        e->cnt[blk] = (uint8_t)n;
        any = any || n > 0;
    }
    /* The transform leaves the values twice as large as the standard's
     * decoder expects them, hence the 2 more in the shift. */
    hadamard4(dc);
    for (int i = 0; i < 16; i++) {
        int32_t v = dc[ZZ[i]], a = v < 0 ? -v : v;
        int32_t level = (a * q->mf[0] + 4 * q->f_intra) >> (q->qbits + 2);
        if (level > LEVEL_MAX) {
            level = LEVEL_MAX;
        }
        e->dc_y[i] = (int16_t)(v < 0 ? -level : level);
    }
    if (q->k >= RANGE_K && any) {
        luma_dc_back(e, dc);
        any = false;
        for (int blk = 0; blk < 16; blk++) {
            if (e->cnt[blk] != 0) {
                e->cnt[blk] = (uint8_t)keep_in_range(e->lev[blk], 1, dc[BLK_Y[blk] + BLK_X[blk] / 4], q);
                any = any || e->cnt[blk] != 0;
            }
        }
    }
    return any;
}

/* How much a block of small values is worth keeping: 9 or more if any
 * value is larger than 1, else less the further apart its ones are. */
static int worth(const int16_t *lv, int first)
{
    static const uint8_t BY_RUN[16] = { 3, 2, 2, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
    int score = 0, i = 15;
    while (i >= first && lv[i] == 0) {
        i--;
    }
    while (i >= first) {
        if (lv[i] > 1 || lv[i] < -1) {
            return 9;
        }
        int run = 0;
        i--;
        while (i >= first && lv[i] == 0) {
            i--;
            run++;
        }
        score += BY_RUN[run];
    }
    return score;
}

/* An inter macroblock's luma: the differences from the last picture at
 * `ref`. each: the sum of absolute differences of every 4 x 4 block, row
 * by row. Returns the four bits of coded_block_pattern, one for each
 * quarter of the macroblock that has a value. */
static int luma_inter(h264e_t *e, const uint8_t *ref, int stride, const uint16_t *each)
{
    const quant_t *q = &e->qy;
    int score[4] = { 0, 0, 0, 0 }, all = 0, bits = 0;
    for (int blk = 0; blk < 16; blk++) {
        int16_t *lv = e->lev[blk];
        int n = 0;
        if (each[BLK_Y[blk] + BLK_X[blk] / 4] <= q->zero_sad) {
            memset(lv, 0, 16 * sizeof(lv[0]));      /* the transform would say the same */
        } else {
            int32_t y[16];
            forward4(e->src + BLK_Y[blk] * 16 + BLK_X[blk], 16, ref + BLK_Y[blk] * stride + BLK_X[blk], stride, y);
            if (all_zero(y, q->dead_inter, 0)) {
                memset(lv, 0, 16 * sizeof(lv[0]));
            } else {
                for (int i = 0; i < 16; i++) {
                    lv[i] = (int16_t)quant(y[ZZ[i]], q->mf[CLASS[ZZ[i]]], q->f_inter, q->qbits);
                    n += lv[i] != 0;
                }
                if (q->k >= RANGE_K && n > 0) {
                    n = keep_in_range(lv, 0, 0, q);
                }
            }
        }
        e->cnt[blk] = (uint8_t)n;
        if (n > 0) {
            score[blk >> 2] += worth(lv, 0);
        }
    }
    /* A quarter that is not worth its bits is dropped, and so is the
     * whole luma (DROP_QUARTER, DROP_LUMA). */
    for (int i = 0; i < 4; i++) {
        all += score[i];
    }
    for (int i = 0; i < 4; i++) {
        if (score[i] < DROP_QUARTER || all < DROP_LUMA) {
            for (int blk = i * 4; blk < i * 4 + 4; blk++) {
                if (e->cnt[blk] != 0) {
                    memset(e->lev[blk], 0, 16 * sizeof(e->lev[0][0]));
                    e->cnt[blk] = 0;
                }
            }
        } else {
            bits |= 1 << i;
        }
    }
    return bits;
}

/* Both chroma planes against their predictions. The DC values of the four
 * blocks of a plane go through a 2 x 2 transform (e->dc_c), the others
 * stay with their block (e->lev[16..23][1..15]). inter: the prediction is
 * the last picture. Returns the chroma part of coded_block_pattern: 0
 * nothing, 1 DC values only, 2 others too. */
static int chroma(h264e_t *e, const uint8_t *pu, const uint8_t *pv, int stride, bool inter, const uint16_t *each)
{
    const quant_t *q = &e->qc;
    int32_t f = inter ? q->f_inter : q->f_intra;
    bool any_dc = false, any_ac = false;
    for (int c = 0; c < 2; c++) {
        const uint8_t *s = e->src + 256 + c * 64, *p = c == 0 ? pu : pv;
        int32_t dc[4];
        int score = 0, values = 0;
        for (int b = 0; b < 4; b++) {
            int bx = (b & 1) * 4, by = (b >> 1) * 4, n = 0;
            int32_t y[16];
            int16_t *lv = e->lev[16 + c * 4 + b];
            forward4(s + by * 8 + bx, 8, p + by * stride + bx, stride, y);
            dc[b] = y[0];
            lv[0] = 0;
            if ((inter && each[c * 4 + b] <= q->zero_sad) || all_zero(y, inter ? q->dead_inter : q->dead_intra, 1)) {
                memset(lv, 0, 16 * sizeof(lv[0]));
            } else {
                for (int i = 1; i < 16; i++) {
                    lv[i] = (int16_t)quant(y[ZZ[i]], q->mf[CLASS[ZZ[i]]], f, q->qbits);
                    n += lv[i] != 0;
                }
            }
            e->cnt[16 + c * 4 + b] = (uint8_t)n;
            values += n;
            if (n > 0) {
                score += worth(lv, 1);
            }
        }
        /* As for the luma: a plane of an inter macroblock whose values
         * are not worth their bits keeps its DC values only (DROP_CHROMA). */
        if (inter && score < DROP_CHROMA) {
            for (int b = 0; b < 4; b++) {
                if (e->cnt[16 + c * 4 + b] != 0) {
                    memset(e->lev[16 + c * 4 + b], 0, 16 * sizeof(e->lev[0][0]));
                    e->cnt[16 + c * 4 + b] = 0;
                }
            }
        } else if (values > 0) {
            any_ac = true;
        }
        hadamard2(dc);
        for (int i = 0; i < 4; i++) {
            int32_t a = dc[i] < 0 ? -dc[i] : dc[i];
            int32_t level = (a * q->mf[0] + 2 * f) >> (q->qbits + 1);
            if (level > LEVEL_MAX) {
                level = LEVEL_MAX;
            }
            e->dc_c[c][i] = (int16_t)(dc[i] < 0 ? -level : level);
            any_dc = any_dc || level != 0;
        }
    }
    return any_ac ? 2 : any_dc ? 1 : 0;
}

/* ---- The bits of a macroblock (7.3.5) ---------------------------------- */

/* The two chroma planes of any macroblock: DC values, then the others.
 * cnz gets, for each block, how many values it had. */
static void put_chroma(h264e_t *e, int mb_x, int cbp_chroma, uint8_t cnz[2][4])
{
    bits_t *b = &e->bits;
    memset(cnz, 0, 8);
    if (cbp_chroma != 0) {
        put_block(b, e->dc_c[0], 4, -1);
        put_block(b, e->dc_c[1], 4, -1);
    }
    if (cbp_chroma == 2) {
        for (int c = 0; c < 2; c++) {
            for (int blk = 0; blk < 4; blk++) {
                bool has_a = (blk & 1) != 0 || mb_x > 0, has_b = (blk >> 1) != 0 || e->row > 0;
                int a = (blk & 1) != 0 ? cnz[c][blk - 1] : e->left_nc[4 + c * 2 + (blk >> 1)];
                int above = (blk >> 1) != 0 ? cnz[c][blk - 2] : e->top_nc[mb_x * 8 + 4 + c * 2 + (blk & 1)];
                cnz[c][blk] = (uint8_t)put_block(b, e->lev[16 + c * 4 + blk] + 1, 15, context(a, above, has_a, has_b));
            }
        }
    }
}

/* nC of the luma block at (bx, by), in blocks, from the counts so far. */
static int luma_context(const h264e_t *e, int mb_x, const uint8_t nz[16], int bx, int by)
{
    bool has_a = bx > 0 || mb_x > 0, has_b = by > 0 || e->row > 0;
    int a = bx > 0 ? nz[by * 4 + bx - 1] : e->left_nc[by];
    int above = by > 0 ? nz[(by - 1) * 4 + bx] : e->top_nc[mb_x * 8 + bx];
    return context(a, above, has_a, has_b);
}

/* mb_skip_run, before a macroblock of a picture that is not a key picture. */
static void put_skip_run(h264e_t *e)
{
    if (!e->key) {
        put_ue(&e->bits, e->skip_run);
        e->skip_run = 0;
    }
}

/* An Intra 16x16 macroblock. ac: its luma blocks have values besides the
 * DC ones. nz and cnz get the counts of every block, row by row. */
static void put_intra(h264e_t *e, int mb_x, int luma_mode, int chroma_mode, bool ac, int cbp_chroma, uint8_t nz[16],
                      uint8_t cnz[2][4])
{
    bits_t *b = &e->bits;
    put_skip_run(e);
    /* mb_type says it all (Table 7-11); in a P slice the intra types come after the five inter ones. */
    put_ue(b, (uint32_t)((e->key ? 0 : 5) + 1 + luma_mode + 4 * cbp_chroma + (ac ? 12 : 0)));
    put_ue(b, (uint32_t)chroma_mode);       /* intra_chroma_pred_mode */
    put_se(b, 0);                           /* mb_qp_delta */
    COVER(COVER_MB, luma_mode + 4 * cbp_chroma + (ac ? 12 : 0), e->key ? 0 : 1);
    COVER(COVER_MB, 24 + chroma_mode, e->key ? 0 : 1);
    memset(nz, 0, 16);
    put_block(b, e->dc_y, 16, luma_context(e, mb_x, nz, 0, 0));
    for (int blk = 0; ac && blk < 16; blk++) {
        int bx = BLK_X[blk] / 4, by = BLK_Y[blk] / 4;
        nz[by * 4 + bx] = (uint8_t)put_block(b, e->lev[blk] + 1, 15, luma_context(e, mb_x, nz, bx, by));
    }
    put_chroma(e, mb_x, cbp_chroma, cnz);
}

/* A macroblock sent as its difference from the same place in the last
 * picture: P_L0_16x16 with a motion vector of zero. */
static void put_inter(h264e_t *e, int mb_x, int cbp, uint8_t nz[16], uint8_t cnz[2][4])
{
    bits_t *b = &e->bits;
    uint32_t code = 0;
    while (CBP_INTER[code] != cbp) {
        code++;
    }
    put_skip_run(e);
    put_ue(b, 0);           /* mb_type: P_L0_16x16 */
    put_se(b, 0);           /* mvd_l0, across: the vector that is predicted is zero as well, */
    put_se(b, 0);           /* and down                because every vector here is zero */
    put_ue(b, code);        /* coded_block_pattern */
    COVER(COVER_CBP, cbp, 0);
    memset(nz, 0, 16);
    memset(cnz, 0, 8);
    if (cbp == 0) {
        return;
    }
    put_se(b, 0);           /* mb_qp_delta */
    for (int blk = 0; blk < 16; blk++) {
        if ((cbp & (1 << (blk >> 2))) != 0) {
            int bx = BLK_X[blk] / 4, by = BLK_Y[blk] / 4;
            nz[by * 4 + bx] = (uint8_t)put_block(b, e->lev[blk], 16, luma_context(e, mb_x, nz, bx, by));
        }
    }
    put_chroma(e, mb_x, cbp >> 4, cnz);
}

/* A macroblock as plain samples (I_PCM). */
static void put_plain(h264e_t *e)
{
    bits_t *b = &e->bits;
    put_skip_run(e);
    put_ue(b, e->key ? 25u : 30u);          /* mb_type */
    COVER(COVER_MB, 28, e->key ? 0 : 1);
    if (b->nbits != 0) {
        put_bits(b, 0, 8 - b->nbits);       /* pcm_alignment_zero_bit */
    }
    for (int i = 0; i < 384; i++) {
        put_bits(b, e->src[i], 8);
    }
}

/* ---- Putting a macroblock together again (8.5) ------------------------- */

static void rebuild_luma_intra(h264e_t *e, uint8_t *dst, int d_stride)
{
    const quant_t *q = &e->qy;
    int32_t dc[16];
    luma_dc_back(e, dc);
    for (int blk = 0; blk < 16; blk++) {
        int x = BLK_X[blk], y = BLK_Y[blk];
        uint8_t *at = dst + y * d_stride + x;
        const uint8_t *p = e->pred + y * 16 + x;
        if (e->cnt[blk] == 0) {
            dc_add(at, d_stride, p, 16, dc[y + x / 4]);
        } else {
            int32_t d[16];
            d[0] = dc[y + x / 4];
            for (int i = 1; i < 16; i++) {
                d[ZZ[i]] = e->lev[blk][i] * q->scale[CLASS[ZZ[i]]];
            }
            inverse4_add(at, d_stride, p, 16, d);
        }
    }
}

/* In place: the prediction is what `dst` holds. */
static void rebuild_luma_inter(h264e_t *e, uint8_t *dst, int stride)
{
    const quant_t *q = &e->qy;
    for (int blk = 0; blk < 16; blk++) {
        if (e->cnt[blk] != 0) {
            uint8_t *at = dst + BLK_Y[blk] * stride + BLK_X[blk];
            int32_t d[16];
            for (int i = 0; i < 16; i++) {
                d[ZZ[i]] = e->lev[blk][i] * q->scale[CLASS[ZZ[i]]];
            }
            inverse4_add(at, stride, at, stride, d);
        }
    }
}

/* Both chroma planes. With cbp_chroma 0 the result is the prediction. */
static void rebuild_chroma(h264e_t *e, uint8_t *du, uint8_t *dv, int d_stride, const uint8_t *pu, const uint8_t *pv,
                           int p_stride, int cbp_chroma)
{
    const quant_t *q = &e->qc;
    for (int c = 0; c < 2; c++) {
        uint8_t *dst = c == 0 ? du : dv;
        const uint8_t *p = c == 0 ? pu : pv;
        int32_t dc[4] = { 0, 0, 0, 0 };
        if (cbp_chroma != 0) {
            for (int i = 0; i < 4; i++) {
                dc[i] = e->dc_c[c][i];
            }
            hadamard2(dc);
            for (int i = 0; i < 4; i++) {
                dc[i] = (dc[i] * q->dc_scale * ((int32_t)1 << q->k)) >> 5;
            }
        }
        for (int b = 0; b < 4; b++) {
            int x = (b & 1) * 4, y = (b >> 1) * 4;
            uint8_t *at = dst + y * d_stride + x;
            const uint8_t *from = p + y * p_stride + x;
            if (cbp_chroma == 2 && e->cnt[16 + c * 4 + b] != 0) {
                int32_t d[16];
                d[0] = dc[b];
                for (int i = 1; i < 16; i++) {
                    d[ZZ[i]] = e->lev[16 + c * 4 + b][i] * q->scale[CLASS[ZZ[i]]];
                }
                inverse4_add(at, d_stride, from, p_stride, d);
            } else if (dc[b] != 0 || at != from) {
                dc_add(at, d_stride, from, p_stride, dc[b]);
            }
        }
    }
}

/* ---- One macroblock ---------------------------------------------------- */

/* A macroblock that is not sent: the decoder keeps what it has. */
static void skip_mb(h264e_t *e, int mb_x)
{
    e->skip_run++;
    e->pic.skipped++;
    memset(e->top_nc + mb_x * 8, 0, 8);
    memset(e->left_nc, 0, 8);
    if (!e->cfg.reference) {
        /* Nothing of it may be used to predict the next ones. */
        e->corner_intra = e->top_intra[mb_x] != 0;
        for (int c = 0; c < 3; c++) {
            int size = c == 0 ? 16 : 8;
            e->corner_px[c] = e->line[c][mb_x * size + size - 1];
        }
        e->top_intra[mb_x] = 0;
        e->left_intra = false;
    }
}

static void encode_mb(h264e_t *e, const uint8_t *strip, int lines, int mb_x)
{
    const int width = e->cfg.width;
    const bool ref = e->cfg.reference;
    const size_t mbs_left = (size_t)(e->mb_rows - 1 - e->row) * e->mb_cols + (size_t)(e->mb_cols - 1 - mb_x);
    mb_sig_t sig;
    edge_t g;
    kind_t kind = MB_INTRA;
    uint16_t each_y[16], each_c[8];
    int16_t mean_y[16], mean_c[8];
    unsigned sad_y = 0;
    bool have_luma = false;         /* the luma prediction is chosen and in e->pred */
    int luma_mode = LUMA_DC, chroma_mode = CHROMA_DC, cbp = 0;
    bool ac = false;

    /* Where the macroblock is put together again: in the kept picture, or
     * over the prediction, from where its edges are taken afterwards. */
    uint8_t *dst[3] = { e->pred, e->pred + 256, e->pred + 320 };
    int stride[3] = { 16, 8, 8 };
    if (ref) {
        dst[0] = e->frame[0] + (size_t)e->row * 16 * (size_t)width + (size_t)mb_x * 16;
        dst[1] = e->frame[1] + (size_t)e->row * 8 * (size_t)(width / 2) + (size_t)mb_x * 8;
        dst[2] = e->frame[2] + (size_t)e->row * 8 * (size_t)(width / 2) + (size_t)mb_x * 8;
        stride[0] = width;
        stride[1] = stride[2] = width / 2;
    }

    load_mb(e->src, strip, width, lines, mb_x);
    if (!ref) {
        signature(e->src, e->cfg.threshold == 0, &sig);
    }

    /* What kind of macroblock? */
    if (!e->key && ref) {
        unsigned sad_u, sad_v;
        unsigned most_y = sad_blocks(e->src, dst[0], stride[0], 16, each_y, mean_y, &sad_y);
        unsigned most_u = sad_blocks(e->src + 256, dst[1], stride[1], 8, each_c, mean_c, &sad_u);
        unsigned most_v = sad_blocks(e->src + 320, dst[2], stride[2], 8, each_c + 4, mean_c + 4, &sad_v);
        if (still(&e->qy, 16, most_y, mean_y) && still(&e->qc, 8, most_u, mean_c) &&
            still(&e->qc, 8, most_v, mean_c + 4)) {
            kind = MB_SKIP;
        } else {
            kind = MB_INTER;
            if (sad_y > INTRA_TRY) {
                unsigned intra_sad;
                edges(e, mb_x, dst, stride, &g);
                luma_mode = choose_luma(e, &g, &intra_sad);
                have_luma = true;
                if (intra_sad + INTRA_BIAS < sad_y) {
                    kind = MB_INTRA;
                }
            }
        }
    } else if (!e->key) {
        kind = changed(&sig, &e->shown[e->row * e->mb_cols + mb_x], e->cfg.threshold * 64u) ? MB_INTRA : MB_SKIP;
    }

    /* Its values. */
    if (kind == MB_INTER) {
        cbp = luma_inter(e, dst[0], stride[0], each_y);
        cbp |= chroma(e, dst[1], dst[2], stride[1], true, each_c) << 4;
        if (cbp == 0) {
            kind = MB_SKIP;
        }
    } else if (kind == MB_INTRA) {
        if (!have_luma) {
            unsigned intra_sad;
            edges(e, mb_x, dst, stride, &g);
            luma_mode = choose_luma(e, &g, &intra_sad);
        }
        chroma_mode = choose_chroma(e, &g);
        ac = luma_intra(e);
        cbp = chroma(e, e->pred + 256, e->pred + 320, 8, false, NULL) << 4;
    }
    if (kind == MB_SKIP) {
        skip_mb(e, mb_x);
        return;
    }

    /* Its bits. If they come out longer than the standard allows, the
     * samples go as they are. If the buffer has no room for them and for
     * the shortest form of everything that follows, they are taken back,
     * and this macroblock is written in its shortest form as well. */
    const bits_t before = e->bits;
    const uint32_t run_before = e->skip_run;
    uint8_t nz[16], cnz[2][4];
    if (kind == MB_INTRA) {
        put_intra(e, mb_x, luma_mode, chroma_mode, ac, cbp >> 4, nz, cnz);
    } else {
        put_inter(e, mb_x, cbp, nz, cnz);
    }
    if (e->bits.count - before.count > MB_BITS_MAX) {
        e->bits = before;
        e->skip_run = run_before;
        put_plain(e);
        kind = MB_PLAIN;
        memset(nz, 16, sizeof(nz));
        memset(cnz, 16, sizeof(cnz));
    }
    if (e->bits.full || e->bits.len + (e->key ? 3 * mbs_left + 8 : 12) > e->bits.cap) {
        e->bits = before;
        e->skip_run = run_before;
        e->pic.squeezed++;
        if (!e->key) {
            skip_mb(e, mb_x);       /* it is tried again in the next picture */
            return;
        }
        /* A flat macroblock: the mean of its neighbours and no values.
         * Without the last picture, the next picture must send it anew. */
        edges(e, mb_x, dst, stride, &g);
        memset(&sig, 0xFF, sizeof(sig));
        kind = MB_INTRA;
        luma_mode = LUMA_DC;
        chroma_mode = CHROMA_DC;
        ac = false;
        cbp = 0;
        pred_luma(e->pred, LUMA_DC, &g);
        pred_chroma(e->pred + 256, CHROMA_DC, &g, 1);
        pred_chroma(e->pred + 320, CHROMA_DC, &g, 2);
        memset(e->dc_y, 0, sizeof(e->dc_y));
        memset(e->cnt, 0, sizeof(e->cnt));
        put_intra(e, mb_x, luma_mode, chroma_mode, false, 0, nz, cnz);
    }

    /* What the decoder makes of it. */
    if (kind == MB_PLAIN) {
        for (int y = 0; y < 16; y++) {
            memcpy(dst[0] + y * stride[0], e->src + y * 16, 16);
        }
        for (int y = 0; y < 8; y++) {
            memcpy(dst[1] + y * stride[1], e->src + 256 + y * 8, 8);
            memcpy(dst[2] + y * stride[2], e->src + 320 + y * 8, 8);
        }
    } else if (kind == MB_INTRA) {
        rebuild_luma_intra(e, dst[0], stride[0]);
        rebuild_chroma(e, dst[1], dst[2], stride[1], e->pred + 256, e->pred + 320, 8, cbp >> 4);
    } else {
        rebuild_luma_inter(e, dst[0], stride[0]);
        rebuild_chroma(e, dst[1], dst[2], stride[1], dst[1], dst[2], stride[1], cbp >> 4);
    }
#ifdef H264E_PROBE
    H264E_PROBE(e, mb_x, e->row, dst[0], stride[0], dst[1], dst[2], stride[1]);
#endif

    /* What the next macroblocks need of it. */
    for (int i = 0; i < 4; i++) {
        e->top_nc[mb_x * 8 + i] = nz[12 + i];
        e->left_nc[i] = nz[i * 4 + 3];
    }
    for (int c = 0; c < 2; c++) {
        e->top_nc[mb_x * 8 + 4 + c * 2] = cnz[c][2];
        e->top_nc[mb_x * 8 + 5 + c * 2] = cnz[c][3];
        e->left_nc[4 + c * 2] = cnz[c][1];
        e->left_nc[5 + c * 2] = cnz[c][3];
    }
    if (!ref) {
        e->corner_intra = e->top_intra[mb_x] != 0;
        for (int c = 0; c < 3; c++) {
            int size = c == 0 ? 16 : 8;
            e->corner_px[c] = e->line[c][mb_x * size + size - 1];
            memcpy(e->line[c] + mb_x * size, dst[c] + (size - 1) * size, (size_t)size);
            for (int y = 0; y < size; y++) {
                e->left_px[c][y] = dst[c][y * size + size - 1];
            }
        }
        e->top_intra[mb_x] = 1;
        e->left_intra = true;
        e->shown[e->row * e->mb_cols + mb_x] = sig;
    }
    if (kind == MB_INTER) {
        e->pic.inter++;
    } else {
        e->pic.intra++;
        e->pic.plain = (uint16_t)(e->pic.plain + (kind == MB_PLAIN ? 1 : 0));
    }
}

/* ---- Public calls ------------------------------------------------------ */

/* The lowest level whose pictures may be this large (Table A-1: a limit
 * for the macroblocks of a picture, MaxFS, and one for its longer side,
 * the root of 8 times that), or 0 if none of those used here allows it. */
static int level_for(unsigned mb_cols, unsigned mb_rows)
{
    static const struct {
        uint16_t max_fs;
        uint8_t level_idc;
    } LEVEL[] = { { 1620, 30 }, { 3600, 31 }, { 5120, 32 }, { 8192, 40 }, { 8704, 42 }, { 22080, 50 }, { 36864, 51 } };
    unsigned side = mb_cols > mb_rows ? mb_cols : mb_rows;
    unsigned need = mb_cols * mb_rows, by_side = (side * side + 7) / 8;
    if (by_side > need) {
        need = by_side;
    }
    for (unsigned i = 0; i < sizeof(LEVEL) / sizeof(LEVEL[0]); i++) {
        if (need <= LEVEL[i].max_fs) {
            return LEVEL[i].level_idc;
        }
    }
    return 0;
}

h264e_t *h264e_init(const h264e_config_t *cfg, void *memory, size_t memory_bytes)
{
    if (cfg == NULL || memory == NULL || cfg->width < 16 || cfg->height < 16 || cfg->width % 16 != 0 ||
        cfg->height % 2 != 0 || cfg->width > 4080 || cfg->height > 4080 ||
        level_for(cfg->width / 16u, (cfg->height + 15u) / 16u) == 0 ||
        memory_bytes < H264E_BYTES(cfg->width, cfg->height, cfg->reference)) {
        return NULL;
    }
    h264e_config_t c = *cfg;
    c.qp = c.qp == 0 ? 26 : c.qp;
    c.qp_max = c.qp_max != 0 ? c.qp_max : c.qp > 44 ? c.qp : 44;
    if (c.qp < 10 || c.qp > 51 || c.qp_max > 51 || c.qp_max < c.qp) {
        return NULL;
    }
    /* The state at an address that suits it, whatever the caller gave. */
    uint8_t *at = memory;
    size_t skew = (size_t)((uintptr_t)at % sizeof(void *));
    if (skew != 0) {
        at += sizeof(void *) - skew;
    }
    h264e_t *e = (h264e_t *)(void *)at;
    memset(e, 0, sizeof(*e));
    e->cfg = c;
    e->cfg.deblock = c.deblock && !c.reference;
    e->mb_cols = (uint16_t)(c.width / 16);
    e->mb_rows = (uint16_t)((c.height + 15) / 16);
    e->qp = c.qp;

    size_t mbs = (size_t)e->mb_cols * e->mb_rows;
    at += (sizeof(*e) + 7u) & ~(size_t)7u;
    if (c.reference) {
        size_t luma = (size_t)c.width * e->mb_rows * 16;
        e->frame[0] = at;
        e->frame[1] = at + luma;
        e->frame[2] = at + luma + luma / 4;
        at += luma + luma / 2;
    } else {
        e->shown = (mb_sig_t *)(void *)at;
        at += mbs * sizeof(mb_sig_t);
        e->line[0] = at;
        e->line[1] = at + c.width;
        e->line[2] = at + c.width + c.width / 2;
        at += (size_t)c.width * 2;
        e->top_intra = at;
        at += e->mb_cols;
    }
    e->top_nc = at;
    return e;
}

size_t h264e_sps(const h264e_t *e, uint8_t out[H264E_PARAM_MAX])
{
    bits_t b = { .out = out, .cap = H264E_PARAM_MAX };
    unsigned crop_bottom = (unsigned)(e->mb_rows * 16 - e->cfg.height) / 2;

    out[b.len++] = NAL_SPS;
    put_bits(&b, 66, 8);            /* profile_idc: Baseline */
    put_bits(&b, 0xC0, 8);          /* constraint_set0_flag, constraint_set1_flag; the rest 0 */
    put_bits(&b, (uint32_t)level_for(e->mb_cols, e->mb_rows), 8);       /* level_idc */
    put_ue(&b, 0);                  /* seq_parameter_set_id */
    put_ue(&b, 0);                  /* log2_max_frame_num_minus4: frame_num has 4 bits */
    put_ue(&b, 2);                  /* pic_order_cnt_type: pictures are shown in the order sent */
    put_ue(&b, 1);                  /* max_num_ref_frames */
    put_bits(&b, 0, 1);             /* gaps_in_frame_num_value_allowed_flag */
    put_ue(&b, e->mb_cols - 1u);    /* pic_width_in_mbs_minus1 */
    put_ue(&b, e->mb_rows - 1u);    /* pic_height_in_map_units_minus1 */
    put_bits(&b, 1, 1);             /* frame_mbs_only_flag */
    put_bits(&b, 1, 1);             /* direct_8x8_inference_flag */
    if (crop_bottom != 0) {
        put_bits(&b, 1, 1);         /* frame_cropping_flag */
        put_ue(&b, 0);              /* frame_crop_left_offset, in units of 2 pixels */
        put_ue(&b, 0);              /* frame_crop_right_offset */
        put_ue(&b, 0);              /* frame_crop_top_offset */
        put_ue(&b, crop_bottom);    /* frame_crop_bottom_offset */
    } else {
        put_bits(&b, 0, 1);
    }
    put_bits(&b, 1, 1);             /* vui_parameters_present_flag (Annex E) */
    put_bits(&b, 0, 1);             /* aspect_ratio_info_present_flag */
    put_bits(&b, 0, 1);             /* overscan_info_present_flag */
    put_bits(&b, 1, 1);             /* video_signal_type_present_flag */
    put_bits(&b, 5, 3);             /* video_format: not said */
    put_bits(&b, 1, 1);             /* video_full_range_flag: samples from 0 to 255 */
    put_bits(&b, 1, 1);             /* colour_description_present_flag */
    put_bits(&b, 2, 8);             /* colour_primaries: not said */
    put_bits(&b, 2, 8);             /* transfer_characteristics: not said */
    put_bits(&b, 6, 8);             /* matrix_coefficients: ITU-R BT.601, as cameras and JPEG use */
    put_bits(&b, 0, 1);             /* chroma_loc_info_present_flag */
    put_bits(&b, 0, 1);             /* timing_info_present_flag */
    put_bits(&b, 0, 1);             /* nal_hrd_parameters_present_flag */
    put_bits(&b, 0, 1);             /* vcl_hrd_parameters_present_flag */
    put_bits(&b, 0, 1);             /* pic_struct_present_flag */
    put_bits(&b, 1, 1);             /* bitstream_restriction_flag: lets a player show each */
    put_bits(&b, 1, 1);             /*   picture at once. motion_vectors_over_pic_boundaries_flag */
    put_ue(&b, 0);                  /* max_bytes_per_pic_denom: no limit */
    put_ue(&b, 0);                  /* max_bits_per_mb_denom: no limit beyond the standard's */
    put_ue(&b, 0);                  /* log2_max_mv_length_horizontal: every vector is zero */
    put_ue(&b, 0);                  /* log2_max_mv_length_vertical */
    put_ue(&b, 0);                  /* max_num_reorder_frames: none is held back */
    put_ue(&b, 1);                  /* max_dec_frame_buffering */
    put_trailing(&b);
    return b.len;
}

size_t h264e_pps(const h264e_t *e, uint8_t out[H264E_PARAM_MAX])
{
    bits_t b = { .out = out, .cap = H264E_PARAM_MAX };
    out[b.len++] = NAL_PPS;
    put_ue(&b, 0);                  /* pic_parameter_set_id */
    put_ue(&b, 0);                  /* seq_parameter_set_id */
    put_bits(&b, 0, 1);             /* entropy_coding_mode_flag: CAVLC */
    put_bits(&b, 0, 1);             /* bottom_field_pic_order_in_frame_present_flag */
    put_ue(&b, 0);                  /* num_slice_groups_minus1 */
    put_ue(&b, 0);                  /* num_ref_idx_l0_default_active_minus1 */
    put_ue(&b, 0);                  /* num_ref_idx_l1_default_active_minus1 */
    put_bits(&b, 0, 1);             /* weighted_pred_flag */
    put_bits(&b, 0, 2);             /* weighted_bipred_idc */
    put_se(&b, 0);                  /* pic_init_qp_minus26 */
    put_se(&b, 0);                  /* pic_init_qs_minus26 */
    put_se(&b, 0);                  /* chroma_qp_index_offset */
    put_bits(&b, 1, 1);             /* deblocking_filter_control_present_flag: the slices say */
    put_bits(&b, e->cfg.reference ? 0u : 1u, 1);    /* constrained_intra_pred_flag */
    put_bits(&b, 0, 1);             /* redundant_pic_cnt_present_flag */
    put_trailing(&b);
    return b.len;
}

bool h264e_begin(h264e_t *e, bool key, uint8_t *out, size_t cap)
{
    if (e == NULL || out == NULL || e->open || cap < H264E_PICTURE_MIN(e->cfg.width, e->cfg.height)) {
        return false;
    }
    e->key = key || !e->started;
    if (e->key) {
        e->frame_num = 0;
        /* Two key pictures in a row in the stream must differ in this. One
         * that is lost on the way is not in the stream. (A caller that
         * drops a key picture which was written whole must ask for another
         * key picture twice, or the numbers repeat.) */
        e->idr_now = (e->idr_id == 1) ? 2 : 1;
    } else {
        e->frame_num = (e->frame_num + 1) & 15;
    }
    e->started = false;             /* until this picture is whole */
    e->open = true;
    e->row = 0;
    e->skip_run = 0;
    memset(&e->pic, 0, sizeof(e->pic));
    e->pic.key = e->key;
    e->pic.qp = e->qp;
    set_quant(&e->qy, e->qp);
    set_quant(&e->qc, e->qp < 30 ? e->qp : QP_CHROMA[e->qp - 30]);

    bits_t *b = &e->bits;
    memset(b, 0, sizeof(*b));
    b->out = out;
    b->cap = cap;
    out[b->len++] = e->key ? NAL_KEY_SLICE : NAL_SLICE;
    put_ue(b, 0);                               /* first_mb_in_slice */
    put_ue(b, e->key ? 2 : 0);                  /* slice_type: I or P */
    put_ue(b, 0);                               /* pic_parameter_set_id */
    put_bits(b, e->frame_num, 4);               /* frame_num */
    if (e->key) {
        put_ue(b, e->idr_now);                  /* idr_pic_id */
        put_bits(b, 0, 1);                      /* no_output_of_prior_pics_flag */
        put_bits(b, 0, 1);                      /* long_term_reference_flag */
    } else {
        put_bits(b, 0, 1);                      /* num_ref_idx_active_override_flag */
        put_bits(b, 0, 1);                      /* ref_pic_list_modification_flag_l0 */
        put_bits(b, 0, 1);                      /* adaptive_ref_pic_marking_mode_flag */
    }
    put_se(b, e->qp - 26);                      /* slice_qp_delta */
    if (e->cfg.deblock) {
        put_ue(b, 0);                           /* disable_deblocking_filter_idc: the filter runs */
        put_se(b, 0);                           /* slice_alpha_c0_offset_div2 */
        put_se(b, 0);                           /* slice_beta_offset_div2 */
    } else {
        put_ue(b, 1);                           /* disable_deblocking_filter_idc: no filter */
    }
    return true;
}

bool h264e_rows(h264e_t *e, const uint8_t *yuyv, int lines)
{
    if (e == NULL || yuyv == NULL || !e->open || e->row >= e->mb_rows) {
        return false;
    }
    int want = e->cfg.height - e->row * 16;
    if (lines != (want > 16 ? 16 : want)) {
        return false;
    }
    memset(e->left_nc, 0, sizeof(e->left_nc));
    e->left_intra = false;
    e->corner_intra = false;
    for (int mb_x = 0; mb_x < e->mb_cols; mb_x++) {
        encode_mb(e, yuyv, lines, mb_x);
    }
    e->row++;
    return true;
}

size_t h264e_end(h264e_t *e, h264e_picture_t *info)
{
    if (e == NULL || !e->open) {
        return 0;
    }
    e->open = false;
    if (e->row != e->mb_rows) {
        return 0;                   /* e->started stays false: a key picture comes next */
    }
    bits_t *b = &e->bits;
    if (e->skip_run > 0) {
        put_ue(b, e->skip_run);     /* mb_skip_run of the macroblocks at the end */
    }
    put_trailing(b);                /* rbsp_slice_trailing_bits */
    if (b->full) {
        return 0;                   /* cannot happen: room for this was kept */
    }
    e->started = true;
    if (e->key) {
        e->idr_id = e->idr_now;
    }
    if (info != NULL) {
        *info = e->pic;
    }

    /* The quantiser of the next picture: 6 more halve the bits, roughly. */
    if (e->cfg.picture_bytes != 0) {
        uint64_t aim = (uint64_t)e->cfg.picture_bytes * (e->key ? 4u : 1u);
        uint64_t ratio = ((uint64_t)b->len * 8u) / aim;      /* in eighths */
        int qp = e->qp;
        qp += e->pic.squeezed != 0 || ratio >= 32 ? 8 : ratio >= 16 ? 5 : ratio >= 12 ? 3 : ratio >= 9 ? 1 : 0;
        qp -= ratio <= 4 ? 2 : ratio <= 6 ? 1 : 0;
        e->qp = (uint8_t)(qp < e->cfg.qp ? e->cfg.qp : qp > e->cfg.qp_max ? e->cfg.qp_max : qp);
    }
    return b->len;
}

int h264e_qp(const h264e_t *e)
{
    return e->qp;
}

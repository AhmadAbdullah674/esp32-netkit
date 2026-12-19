/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/* h264_ipcm implementation: the bits of an H.264 Baseline stream made of
 * I_PCM (plain samples) and skipped macroblocks. Field names in the
 * comments are those of the H.264 standard (ITU-T H.264, section 7.3). */

#include "h264_ipcm.h"

/* NAL unit headers: a reference picture in each case. */
#define NAL_SPS         0x67
#define NAL_PPS         0x68
#define NAL_KEY_SLICE   0x65    /* slice of an IDR picture */
#define NAL_SLICE       0x41    /* slice of any other picture */

#define MB_TYPE_I_PCM_IN_I  25  /* mb_type of I_PCM in an I slice ... */
#define MB_TYPE_I_PCM_IN_P  30  /* ... and in a P slice */

/* ---- Writing bits ------------------------------------------------------ */

typedef struct {
    uint8_t *out;
    size_t len;
    uint32_t acc;       /* bits not yet making a whole byte */
    int nbits;
    int zeros;          /* zero bytes just written in a row */
} bits_t;

/* Inside a NAL unit, 00 00 followed by a byte of 3 or less is not allowed
 * (it would look like the start of the next unit); an extra 03 goes in
 * between, which every decoder takes out again. */
static void put_byte(bits_t *b, uint8_t value)
{
    if (b->zeros >= 2 && value <= 3) {
        b->out[b->len++] = 3;
        b->zeros = 0;
    }
    b->out[b->len++] = value;
    b->zeros = (value == 0) ? b->zeros + 1 : 0;
}

static void put_bits(bits_t *b, uint32_t value, int count)
{
    while (count-- > 0) {
        b->acc = (b->acc << 1) | ((value >> count) & 1u);
        if (++b->nbits == 8) {
            put_byte(b, (uint8_t)b->acc);
            b->acc = 0;
            b->nbits = 0;
        }
    }
}

/* ue(v): an unsigned number in Exp-Golomb code. */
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

/* Zero bits up to the next whole byte. */
static void put_align(bits_t *b)
{
    while (b->nbits != 0) {
        put_bits(b, 0, 1);
    }
}

/* rbsp_trailing_bits: a 1, then zeros up to the next whole byte. */
static void put_trailing(bits_t *b)
{
    put_bits(b, 1, 1);
    put_align(b);
}

/* ---- Parameter sets ---------------------------------------------------- */

bool h264_init(h264_t *h, int width, int height)
{
    if (h == NULL || width < 16 || height < 16 || (width & 1) != 0 || (height & 1) != 0 ||
        width > 4080 || height > 4080) {
        return false;
    }
    h->width = (uint16_t)width;
    h->height = (uint16_t)height;
    h->mb_cols = (uint16_t)((width + 15) / 16);
    h->mb_rows = (uint16_t)((height + 15) / 16);
    h->frame_num = 0;
    h->idr_id = 0;
    h->key = true;
    return true;
}

size_t h264_sps(const h264_t *h, uint8_t out[H264_PARAM_MAX])
{
    bits_t b = { .out = out };
    unsigned crop_right = (unsigned)(h->mb_cols * 16 - h->width) / 2;
    unsigned crop_bottom = (unsigned)(h->mb_rows * 16 - h->height) / 2;

    out[b.len++] = NAL_SPS;
    put_bits(&b, 66, 8);            /* profile_idc: Baseline */
    put_bits(&b, 0xC0, 8);          /* constraint_set0_flag, constraint_set1_flag; the rest 0 */
    put_bits(&b, 30, 8);            /* level_idc: 3.0 */
    put_ue(&b, 0);                  /* seq_parameter_set_id */
    put_ue(&b, 0);                  /* log2_max_frame_num_minus4: frame_num has 4 bits */
    put_ue(&b, 2);                  /* pic_order_cnt_type: pictures are shown in the order sent */
    put_ue(&b, 1);                  /* max_num_ref_frames */
    put_bits(&b, 0, 1);             /* gaps_in_frame_num_value_allowed_flag */
    put_ue(&b, h->mb_cols - 1u);    /* pic_width_in_mbs_minus1 */
    put_ue(&b, h->mb_rows - 1u);    /* pic_height_in_map_units_minus1 */
    put_bits(&b, 1, 1);             /* frame_mbs_only_flag */
    put_bits(&b, 1, 1);             /* direct_8x8_inference_flag */
    if (crop_right != 0 || crop_bottom != 0) {
        put_bits(&b, 1, 1);         /* frame_cropping_flag */
        put_ue(&b, 0);              /* frame_crop_left_offset, in units of 2 pixels */
        put_ue(&b, crop_right);     /* frame_crop_right_offset */
        put_ue(&b, 0);              /* frame_crop_top_offset */
        put_ue(&b, crop_bottom);    /* frame_crop_bottom_offset */
    } else {
        put_bits(&b, 0, 1);
    }
    put_bits(&b, 0, 1);             /* vui_parameters_present_flag */
    put_trailing(&b);
    return b.len;
}

size_t h264_pps(const h264_t *h, uint8_t out[H264_PARAM_MAX])
{
    bits_t b = { .out = out };
    (void)h;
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
    put_ue(&b, 0);                  /* pic_init_qp_minus26: se(0) */
    put_ue(&b, 0);                  /* pic_init_qs_minus26 */
    put_ue(&b, 0);                  /* chroma_qp_index_offset */
    put_bits(&b, 1, 1);             /* deblocking_filter_control_present_flag: slices switch the filter off */
    put_bits(&b, 0, 1);             /* constrained_intra_pred_flag */
    put_bits(&b, 0, 1);             /* redundant_pic_cnt_present_flag */
    put_trailing(&b);
    return b.len;
}

/* ---- Pictures and slices ----------------------------------------------- */

void h264_begin_picture(h264_t *h, bool key)
{
    h->key = key;
    if (key) {
        h->frame_num = 0;
        /* Two key pictures in a row must differ in this. 1 and 2 take the
         * same number of bits, so every key picture has the same size. */
        h->idr_id = (h->idr_id == 1) ? 2 : 1;
    } else {
        h->frame_num = (h->frame_num + 1) & 15;
    }
}

/* What leads from one macroblock to the next, or to the end of the slice. */
static void put_mb_start(bits_t *b, bool key, unsigned skip_run, bool coded)
{
    if (!key && (coded || skip_run > 0)) {
        put_ue(b, skip_run);                    /* mb_skip_run */
    }
    if (coded) {
        put_ue(b, key ? MB_TYPE_I_PCM_IN_I : MB_TYPE_I_PCM_IN_P);   /* mb_type */
        put_align(b);                           /* pcm_alignment_zero_bit */
    } else {
        put_trailing(b);                        /* rbsp_slice_trailing_bits */
    }
}

size_t h264_slice_head(const h264_t *h, int row, unsigned skip_run, bool coded, uint8_t *out)
{
    bits_t b = { .out = out };
    out[b.len++] = h->key ? NAL_KEY_SLICE : NAL_SLICE;
    put_ue(&b, (uint32_t)row * h->mb_cols);     /* first_mb_in_slice */
    put_ue(&b, h->key ? 2 : 0);                 /* slice_type: I or P */
    put_ue(&b, 0);                              /* pic_parameter_set_id */
    put_bits(&b, h->frame_num, 4);              /* frame_num */
    if (h->key) {
        put_ue(&b, h->idr_id);                  /* idr_pic_id */
        put_bits(&b, 0, 1);                     /* no_output_of_prior_pics_flag */
        put_bits(&b, 0, 1);                     /* long_term_reference_flag */
    } else {
        put_bits(&b, 0, 1);                     /* num_ref_idx_active_override_flag */
        put_bits(&b, 0, 1);                     /* ref_pic_list_modification_flag_l0 */
        put_bits(&b, 0, 1);                     /* adaptive_ref_pic_marking_mode_flag */
    }
    put_ue(&b, 0);                              /* slice_qp_delta: se(0) */
    put_ue(&b, 1);                              /* disable_deblocking_filter_idc: no filter */
    put_mb_start(&b, h->key, skip_run, coded);
    return b.len;
}

size_t h264_mb_gap(const h264_t *h, unsigned skip_run, bool coded, uint8_t *out)
{
    bits_t b = { .out = out };
    put_mb_start(&b, h->key, skip_run, coded);
    return b.len;
}

size_t h264_key_slice_size(const h264_t *h, int row)
{
    /* As the writer is during a key picture, whatever it is writing now:
     * the answer must not depend on when it is asked for. */
    h264_t k = *h;
    k.key = true;
    k.frame_num = 0;
    k.idr_id = 1;
    uint8_t tmp[H264_HEAD_MAX];
    size_t head = h264_slice_head(&k, row, 0, true, tmp);
    size_t between = h264_mb_gap(&k, 0, true, tmp);
    size_t end = h264_mb_gap(&k, 0, false, tmp);
    return head + (size_t)k.mb_cols * H264_MB_BYTES + (size_t)(k.mb_cols - 1) * between + end;
}

size_t h264_key_picture_size(const h264_t *h)
{
    size_t total = 0;
    for (int row = 0; row < h->mb_rows; row++) {
        total += 4 + h264_key_slice_size(h, row);
    }
    return total;
}

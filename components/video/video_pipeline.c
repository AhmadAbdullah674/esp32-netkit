/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/* video_pipeline implementation. See video_pipeline.h. */

#include "video_pipeline.h"

#include <stdlib.h>
#include <string.h>

#include "fmp4.h"
#include "h264_ipcm.h"
#include "h264e.h"

#define STRIP_LINES     16
#define OUT_BYTES       2880        /* collected before each write to the sink: two network packets */
#define TIMESCALE       1000        /* times in the stream are milliseconds */
#define EMPTY_SLICE_MAX (4 + H264_HEAD_MAX)
#define ENCODER_BYTES   48000       /* what h264e may take if the caller does not say */
#define PICTURE_BYTES   48000       /* the largest buffer for a compressed picture if the caller does not say */

/* What a macroblock looked like when it was last sent: the sums of its
 * four luma quarters and of its two colour planes (64 samples each), which
 * say how far it has moved since, and a checksum of all its samples, which
 * says whether it is the same at all. */
typedef struct {
    uint16_t sum[6];
    uint32_t check;
} mb_sig_t;

struct video_pipeline {
    video_config_t cfg;
    frame_info_t info;
    h264_t h264;                /* the plain codec; the other one takes the picture's size in macroblocks from it */
    uint8_t *strip;             /* 16 lines from the source */
    uint8_t *out;               /* plain: on its way to the sink */
    size_t out_len;
    uint8_t *delta;             /* plain: a whole picture of changed parts */
    size_t delta_cap;
    mb_sig_t *shown;            /* plain, per macroblock: what the viewers have */
    void *enc_memory;           /* h264: what the encoder works in */
    h264e_t *enc;               /* h264: the encoder, inside enc_memory */
    uint8_t *picture;           /* h264: one fragment, whole: its head, the picture's length, the picture */
    size_t picture_cap;         /* h264: bytes for the length and the picture */
    uint8_t init[FMP4_INIT_MAX];
    uint32_t sequence;          /* fragments written */
    uint32_t start_ms;          /* time of the first frame */
    uint32_t last_time;         /* of the last picture, in the stream's time */
    uint16_t since_key;         /* pictures since the last key picture */
    uint32_t changed_last;      /* macroblocks that differed in the last picture */
    bool need_key;
    bool src_failed;            /* in the frame being read */
    bool init_given;            /* the sink has the init segment */
    video_stats_t stats;
};

static const char *s_error = "";

const char *video_last_error(void)
{
    return s_error;
}

/* ---- Macroblocks ------------------------------------------------------- */

/* Copy one macroblock out of 16 lines of YUYV: 256 luma samples, then 64
 * Cb, then 64 Cr. The source has colour on every line and H.264 wants it
 * on every second one, so each colour sample is the mean of two lines.
 * No sample may be 0 (h264_ipcm.h). */
static void mb_from_yuyv(const uint8_t *strip, int width, int mb_x, uint8_t *mb)
{
    size_t line_bytes = (size_t)width * 2;
    const uint8_t *corner = strip + (size_t)mb_x * 32;
    uint8_t *cb = mb + 256, *cr = mb + 320;

    for (int r = 0; r < 16; r++) {
        const uint8_t *line = corner + (size_t)r * line_bytes;
        for (int c = 0; c < 16; c++) {
            uint8_t y = line[c * 2];
            *mb++ = y != 0 ? y : 1;
        }
    }
    for (int r = 0; r < 8; r++) {
        const uint8_t *upper = corner + (size_t)r * 2 * line_bytes;
        const uint8_t *lower = upper + line_bytes;
        for (int c = 0; c < 8; c++) {
            unsigned u = (upper[c * 4 + 1] + lower[c * 4 + 1] + 1u) >> 1;
            unsigned v = (upper[c * 4 + 3] + lower[c * 4 + 3] + 1u) >> 1;
            *cb++ = (uint8_t)(u != 0 ? u : 1);
            *cr++ = (uint8_t)(v != 0 ? v : 1);
        }
    }
}

static void mb_signature(const uint8_t *mb, mb_sig_t *sig)
{
    uint32_t check = 2166136261u;           /* FNV-1a */
    for (int i = 0; i < H264_MB_BYTES; i++) {
        check = (check ^ mb[i]) * 16777619u;
    }
    memset(sig, 0, sizeof(*sig));
    sig->check = check;
    for (int r = 0; r < 16; r++) {
        for (int c = 0; c < 16; c++) {
            sig->sum[(r >> 3) * 2 + (c >> 3)] += *mb++;
        }
    }
    for (int i = 0; i < 64; i++) {
        sig->sum[4] += mb[i];
        sig->sum[5] += mb[64 + i];
    }
}

/* limit: how far a sum (of 64 samples) may be off; 0: any difference counts. */
static bool mb_changed(const mb_sig_t *now, const mb_sig_t *shown, unsigned limit)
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

/* ---- Small helpers ----------------------------------------------------- */

static void out_flush(video_pipeline_t *v)
{
    if (v->out_len > 0) {
        v->cfg.sink->write(v->cfg.sink, v->out, v->out_len);
        v->stats.bytes += (uint32_t)v->out_len;
        v->out_len = 0;
    }
}

/* Room for n more bytes (n <= OUT_BYTES) in the output buffer. */
static uint8_t *out_room(video_pipeline_t *v, size_t n)
{
    if (v->out_len + n > OUT_BYTES) {
        out_flush(v);
    }
    uint8_t *at = v->out + v->out_len;
    v->out_len += n;
    return at;
}

static void out_put(video_pipeline_t *v, const uint8_t *data, size_t len)
{
    while (len > 0) {
        size_t n = len < OUT_BYTES ? len : OUT_BYTES;
        memcpy(out_room(v, n), data, n);
        data += n;
        len -= n;
    }
}

static void put_be32(uint8_t *at, size_t value)
{
    at[0] = (uint8_t)(value >> 24);
    at[1] = (uint8_t)(value >> 16);
    at[2] = (uint8_t)(value >> 8);
    at[3] = (uint8_t)value;
}

/* The next 16 lines of the frame into v->strip. At the bottom of a picture
 * whose height is not a multiple of 16, the last line is repeated (those
 * lines are not shown). After a failure of the source the rest of the
 * picture is grey: a picture that was begun must be completed, because
 * its size has already been sent. */
static void next_strip(video_pipeline_t *v, int row)
{
    size_t line_bytes = (size_t)v->info.width * 2;
    int lines = v->info.height - row * STRIP_LINES;
    if (lines > STRIP_LINES) {
        lines = STRIP_LINES;
    }
    if (!v->src_failed && !v->cfg.src->read(v->cfg.src, v->strip, lines)) {
        v->src_failed = true;
    }
    if (v->src_failed) {
        memset(v->strip, 0x80, STRIP_LINES * line_bytes);
        return;
    }
    for (int i = lines; i < STRIP_LINES; i++) {
        memcpy(v->strip + (size_t)i * line_bytes, v->strip + (size_t)(lines - 1) * line_bytes, line_bytes);
    }
}

static void begin_unit(video_pipeline_t *v, bool key, uint32_t time, size_t picture_bytes)
{
    uint8_t head[FMP4_FRAGMENT_HEAD];
    fmp4_fragment_head(head, ++v->sequence, time, TIMESCALE / v->info.fps, (uint32_t)picture_bytes, key);
    v->cfg.sink->begin(v->cfg.sink, key, sizeof(head) + picture_bytes);
    out_put(v, head, sizeof(head));
    v->stats.last_bytes = (uint32_t)picture_bytes;
}

/* ---- Pictures ---------------------------------------------------------- */

/* A key picture: every macroblock, straight through to the sink. */
static void write_key_picture(video_pipeline_t *v, uint32_t time)
{
    h264_t *h = &v->h264;
    unsigned limit = v->cfg.threshold * 64u;
    uint32_t changed = 0;
    uint8_t bits[H264_HEAD_MAX];

    h264_begin_picture(h, true);
    begin_unit(v, true, time, h264_key_picture_size(h));
    for (int row = 0; row < h->mb_rows; row++) {
        next_strip(v, row);
        put_be32(out_room(v, 4), h264_key_slice_size(h, row));
        out_put(v, bits, h264_slice_head(h, row, 0, true, bits));
        for (int x = 0; x < h->mb_cols; x++) {
            if (x > 0) {
                out_put(v, bits, h264_mb_gap(h, 0, true, bits));
            }
            uint8_t *mb = out_room(v, H264_MB_BYTES);
            mb_from_yuyv(v->strip, v->info.width, x, mb);

            mb_sig_t sig, *shown = &v->shown[row * h->mb_cols + x];
            mb_signature(mb, &sig);
            if (mb_changed(&sig, shown, limit)) {
                changed++;
            }
            *shown = sig;
        }
        out_put(v, bits, h264_mb_gap(h, 0, false, bits));
    }
    out_flush(v);
    v->cfg.sink->end(v->cfg.sink);

    /* The first picture has nothing to differ from. */
    v->changed_last = (v->stats.key_pictures == 0) ? 0 : changed;
    v->since_key = 0;
    v->stats.key_pictures++;
}

/* A picture of changes only. It is put together in v->delta first: what it
 * will hold, and so its size, is known only when its last line has come. */
static void write_delta_picture(video_pipeline_t *v, uint32_t time)
{
    h264_t *h = &v->h264;
    unsigned limit = v->cfg.threshold * 64u;
    uint32_t changed = 0, sent = 0;
    size_t used = 0;
    uint8_t mb[H264_MB_BYTES];

    h264_begin_picture(h, false);
    for (int row = 0; row < h->mb_rows; row++) {
        next_strip(v, row);
        size_t still_to_come = (size_t)(h->mb_rows - row - 1) * EMPTY_SLICE_MAX;
        size_t slice = used;
        unsigned run = 0;           /* macroblocks skipped since the last one sent */
        bool begun = false;         /* the slice's start has been written */

        used += 4;                  /* the slice's length goes here */
        for (int x = 0; x < h->mb_cols; x++) {
            mb_sig_t sig, *shown = &v->shown[row * h->mb_cols + x];
            mb_from_yuyv(v->strip, v->info.width, x, mb);
            mb_signature(mb, &sig);
            if (!mb_changed(&sig, shown, limit)) {
                run++;
                continue;
            }
            changed++;
            /* It needs room, and so do the end of this slice and the slices to come. */
            if (used + H264_HEAD_MAX + H264_MB_BYTES + H264_GAP_MAX + still_to_come > v->delta_cap) {
                run++;              /* the viewers keep the old one; it is tried again next time */
                continue;
            }
            used += begun ? h264_mb_gap(h, run, true, v->delta + used)
                          : h264_slice_head(h, row, run, true, v->delta + used);
            memcpy(v->delta + used, mb, H264_MB_BYTES);
            used += H264_MB_BYTES;
            *shown = sig;
            begun = true;
            run = 0;
            sent++;
        }
        used += begun ? h264_mb_gap(h, run, false, v->delta + used)
                      : h264_slice_head(h, row, run, false, v->delta + used);
        put_be32(v->delta + slice, used - slice - 4);
    }

    begin_unit(v, false, time, used);
    out_put(v, v->delta, used);
    out_flush(v);
    v->cfg.sink->end(v->cfg.sink);

    v->changed_last = changed;
    v->since_key++;
    v->stats.parts_sent += sent;
    v->stats.parts_held += changed - sent;
    v->stats.parts_skipped += (uint32_t)h->mb_cols * h->mb_rows - changed;
}

/* A compressed picture. Its size is known only when its last line has
 * come, so the encoder writes it into v->picture, behind the room for the
 * fragment's head and for the picture's length, and the whole fragment
 * goes to the sink from there, without being copied again. key: a key
 * picture is wanted (the encoder makes one by itself too, as the first
 * picture and after a picture it could not finish). Returns false if
 * there is no picture: nothing went to the sink then. */
static bool write_coded_picture(video_pipeline_t *v, bool key, uint32_t time)
{
    video_sink_t *sink = v->cfg.sink;
    uint8_t *unit = v->picture + FMP4_FRAGMENT_HEAD;    /* 4 bytes of length, then the NAL unit */
    h264e_picture_t pic;
    size_t len = 0;

    if (h264e_begin(v->enc, key, unit + 4, v->picture_cap - 4)) {
        for (int row = 0; row < v->h264.mb_rows; row++) {
            int lines = v->info.height - row * STRIP_LINES;
            next_strip(v, row);
            h264e_rows(v->enc, v->strip, lines < STRIP_LINES ? lines : STRIP_LINES);
        }
        len = h264e_end(v->enc, &pic);      /* 0 if a call above failed */
    }
    if (len == 0) {
        return false;
    }

    size_t total = FMP4_FRAGMENT_HEAD + 4 + len;
    put_be32(unit, len);
    fmp4_fragment_head(v->picture, ++v->sequence, time, TIMESCALE / v->info.fps, (uint32_t)(len + 4), pic.key);
    sink->begin(sink, pic.key, total);
    for (size_t at = 0; at < total;) {
        size_t n = total - at < OUT_BYTES ? total - at : OUT_BYTES;
        sink->write(sink, v->picture + at, n);
        at += n;
    }
    sink->end(sink);

    v->since_key = pic.key ? 0 : (uint16_t)(v->since_key + 1);
    v->stats.bytes += (uint32_t)total;
    v->stats.last_bytes = (uint32_t)(len + 4);
    v->stats.last_qp = pic.qp;
    v->stats.key_pictures += pic.key ? 1u : 0u;
    v->stats.parts_sent += (uint32_t)pic.intra + pic.inter;
    v->stats.parts_skipped += pic.skipped;
    v->stats.parts_held += pic.squeezed;
    return true;
}

/* ---- Setting up -------------------------------------------------------- */

/* What the plain codec needs, and the stream's description into v->init.
 * Returns the length of that, or 0 on failure (s_error says why). */
static size_t setup_plain(video_pipeline_t *v)
{
    size_t mbs = (size_t)v->h264.mb_cols * v->h264.mb_rows;
    v->delta_cap = v->cfg.skip ? v->cfg.skip_buffer : 0;
    /* Even a picture in which nothing changed takes a few bytes for every slice. */
    if (v->cfg.skip && v->delta_cap < (size_t)v->h264.mb_rows * EMPTY_SLICE_MAX + 1024) {
        v->delta_cap = (size_t)v->h264.mb_rows * EMPTY_SLICE_MAX + 1024;
    }
    v->out = malloc(OUT_BYTES);
    v->shown = calloc(mbs, sizeof(mb_sig_t));
    v->delta = v->cfg.skip ? malloc(v->delta_cap) : NULL;
    if (v->out == NULL || v->shown == NULL || (v->cfg.skip && v->delta == NULL)) {
        s_error = "out of memory";
        return 0;
    }

    uint8_t sps[H264_PARAM_MAX], pps[H264_PARAM_MAX];
    const fmp4_config_t mp4 = {
        .width = v->info.width, .height = v->info.height, .timescale = TIMESCALE,
        .sps = sps, .sps_len = h264_sps(&v->h264, sps),
        .pps = pps, .pps_len = h264_pps(&v->h264, pps),
    };
    size_t init_len = fmp4_init_segment(&mp4, v->init, sizeof(v->init));
    if (init_len == 0) {
        s_error = "the stream description does not fit";
    }
    return init_len;
}

/* The same for the compressed codec: the encoder, the buffer for one
 * picture, and the stream's description with the encoder's parameter sets. */
static size_t setup_coded(video_pipeline_t *v)
{
    const int width = v->info.width, height = v->info.height;
    const size_t limit = v->cfg.encoder_memory != 0 ? v->cfg.encoder_memory : ENCODER_BYTES;

    if (v->cfg.qp != 0 && (v->cfg.qp < 10 || v->cfg.qp > 51)) {
        s_error = "qp must be 0 or from 10 to 51";
        return 0;
    }
    h264e_config_t enc = {
        .width = v->info.width, .height = v->info.height,
        .qp = v->cfg.qp, .picture_bytes = v->cfg.picture_bytes,
        /* The last picture is of use only where pictures build on it. */
        .reference = v->cfg.skip && H264E_BYTES(width, height, true) <= limit,
    };
    if (!enc.reference) {
        enc.threshold = v->cfg.threshold;
        enc.deblock = true;
    }
    size_t memory = H264E_BYTES(width, height, enc.reference);
    if (memory > limit) {
        s_error = "encoder_memory is too small for pictures of this size";
        return 0;
    }

    /* The buffer holds the picture and the 4 bytes of its length. */
    size_t smallest = H264E_PICTURE_MIN(width, height);
    size_t cap = v->cfg.picture_buffer;
    if (cap == 0) {
        cap = (size_t)width * (size_t)height / 3;
        if (cap > PICTURE_BYTES) {
            cap = PICTURE_BYTES;
        }
        if (cap < smallest + 1024) {
            cap = smallest + 1024;
        }
    }
    if (cap < smallest + 4) {
        cap = smallest + 4;
    }
    v->picture_cap = cap;
    v->enc_memory = malloc(memory);
    v->picture = malloc(FMP4_FRAGMENT_HEAD + cap);
    if (v->enc_memory == NULL || v->picture == NULL) {
        s_error = "out of memory";
        return 0;
    }
    v->enc = h264e_init(&enc, v->enc_memory, memory);
    if (v->enc == NULL) {
        s_error = "the encoder does not accept pictures of this size";
        return 0;
    }

    uint8_t sps[H264E_PARAM_MAX], pps[H264E_PARAM_MAX];
    const fmp4_config_t mp4 = {
        .width = v->info.width, .height = v->info.height, .timescale = TIMESCALE,
        .sps = sps, .sps_len = h264e_sps(v->enc, sps),
        .pps = pps, .pps_len = h264e_pps(v->enc, pps),
    };
    size_t init_len = fmp4_init_segment(&mp4, v->init, sizeof(v->init));
    if (init_len == 0) {
        s_error = "the stream description does not fit";
    }
    return init_len;
}

/* ---- Public calls ------------------------------------------------------ */

video_pipeline_t *video_pipeline_create(const video_config_t *cfg)
{
    if (cfg == NULL || cfg->src == NULL || cfg->sink == NULL || cfg->sink->begin == NULL ||
        cfg->sink->write == NULL || cfg->sink->end == NULL) {
        s_error = "bad argument";
        return NULL;
    }
    if (cfg->codec != VIDEO_CODEC_PLAIN && cfg->codec != VIDEO_CODEC_H264) {
        s_error = "codec must be VIDEO_CODEC_PLAIN or VIDEO_CODEC_H264";
        return NULL;
    }
    video_pipeline_t *v = calloc(1, sizeof(*v));
    if (v == NULL) {
        s_error = "out of memory";
        return NULL;
    }
    v->cfg = *cfg;
    if (v->cfg.key_interval == 0) {
        v->cfg.key_interval = 50;
    }
    if (v->cfg.skip_buffer == 0) {
        v->cfg.skip_buffer = 12000;
    }
    if (!cfg->src->open(cfg->src, &v->info)) {
        s_error = frame_src_last_error();
        free(v);
        return NULL;
    }
    if (v->info.width % 16 != 0 || v->info.fps == 0 || !h264_init(&v->h264, v->info.width, v->info.height)) {
        s_error = "the frame width must be a multiple of 16 and the height even";
        free(v);
        return NULL;
    }

    v->stats.codec = v->cfg.codec;
    v->strip = malloc((size_t)STRIP_LINES * v->info.width * 2);
    if (v->strip == NULL) {
        s_error = "out of memory";
        video_pipeline_destroy(v);
        return NULL;
    }
    size_t init_len = v->cfg.codec == VIDEO_CODEC_H264 ? setup_coded(v) : setup_plain(v);
    if (init_len == 0) {
        video_pipeline_destroy(v);
        return NULL;
    }
    if (cfg->sink->init != NULL) {
        cfg->sink->init(cfg->sink, v->init, init_len);
    }
    v->init_given = true;
    v->need_key = true;
    return v;
}

video_result_t video_pipeline_step(video_pipeline_t *v)
{
    video_sink_t *sink = v->cfg.sink;
    frame_src_t *src = v->cfg.src;
    uint32_t now = 0;

    if (sink->wanted != NULL && !sink->wanted(sink)) {
        return VIDEO_IDLE;
    }
    if (sink->key_wanted != NULL && sink->key_wanted(sink)) {
        v->need_key = true;
    }
    if (!src->begin(src, &now)) {
        v->stats.source_failures++;
        return VIDEO_NO_FRAME;
    }

    /* Times in the stream start at 0 and must always move forward. */
    if (v->sequence == 0) {
        v->start_ms = now;
    }
    uint32_t time = now - v->start_ms;
    if (v->sequence > 0 && time <= v->last_time) {
        time = v->last_time + 1;
    }
    v->last_time = time;

    bool key = !v->cfg.skip || v->need_key || v->since_key + 1 >= v->cfg.key_interval;
    bool written = true;

    v->src_failed = false;
    v->need_key = false;
    if (v->cfg.codec == VIDEO_CODEC_H264) {
        written = write_coded_picture(v, key, time);
    } else {
        /* A picture of changes, if they are likely to fit: as many
         * macroblocks as changed last time, and the ends of all slices. */
        size_t expected = (size_t)v->changed_last * (H264_MB_BYTES + H264_GAP_MAX) +
                          (size_t)v->h264.mb_rows * EMPTY_SLICE_MAX;
        if (key || expected > v->delta_cap) {
            write_key_picture(v, time);
        } else {
            write_delta_picture(v, time);
        }
    }
    src->end(src);
    if (!written) {
        v->need_key = true;         /* the encoder starts again with a key picture */
        v->stats.source_failures++;
        return VIDEO_NO_FRAME;
    }
    v->stats.pictures++;

    if (v->src_failed) {
        v->need_key = true;         /* part of that picture was grey */
        v->stats.source_failures++;
        return VIDEO_NO_FRAME;
    }
    return VIDEO_PICTURE;
}

void video_pipeline_get_info(const video_pipeline_t *v, frame_info_t *info)
{
    *info = v->info;
}

void video_pipeline_get_stats(const video_pipeline_t *v, video_stats_t *stats)
{
    *stats = v->stats;
}

void video_pipeline_destroy(video_pipeline_t *v)
{
    if (v != NULL) {
        if (v->init_given && v->cfg.sink->init != NULL) {
            v->cfg.sink->init(v->cfg.sink, NULL, 0);    /* it points into v */
        }
        free(v->strip);
        free(v->out);
        free(v->delta);
        free(v->shown);
        free(v->enc_memory);
        free(v->picture);
        free(v);
    }
}

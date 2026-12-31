/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/*
 * Tests for the video path: h264_ipcm, fmp4, video_pipeline, stream_http.
 * No camera and no network needed: the frames are made here, and the
 * stream is fetched from this board's own server through 127.0.0.1.
 *
 * Whether a player accepts the stream cannot be tested on the board; that
 * is "./run.sh camera_streamer video-check", which decodes it with ffmpeg
 * on the computer.
 *
 * The compressed codec (h264e behind the pipeline) is tested here for what
 * the board can tell: sizes, key pictures, counters, memory. That a
 * decoder shows the right pictures is checked on a computer, by
 * tools/h264e_check.py and tools/h264e_pipeline_check.py.
 */

#include <stdlib.h>
#include <string.h>

#include "diag.h"
#include "fmp4.h"
#include "frame_src.h"
#include "h264_ipcm.h"
#include "net_http.h"
#include "net_http_server.h"
#include "net_socket.h"
#include "osal.h"
#include "stream_http.h"
#include "unity.h"
#include "video_pipeline.h"

#define W  160
#define H  120
#define MB_COLS  10
#define MB_ROWS  8

static uint32_t be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

/* ---- A frame source the tests control ---------------------------------- */

typedef struct {
    frame_src_t base;
    uint8_t fill;           /* every byte of the frame */
    int spot;               /* macroblocks, from the top left, that get another value; -1: the whole frame is noise */
    uint8_t spot_value;
    int fail_at_line;       /* read() fails from this line on; -1: never */
    int line;
    uint32_t frames;
    uint32_t seed;
} test_src_t;

static bool tsrc_open(frame_src_t *src, frame_info_t *info)
{
    (void)src;
    info->width = W;
    info->height = H;
    info->fps = 5;
    return true;
}

static bool tsrc_begin(frame_src_t *src, uint32_t *time_ms)
{
    test_src_t *s = (test_src_t *)src;
    *time_ms = s->frames++ * 200;
    s->line = 0;
    return true;
}

static bool tsrc_read(frame_src_t *src, uint8_t *buf, int lines)
{
    test_src_t *s = (test_src_t *)src;
    if (s->fail_at_line >= 0 && s->line + lines > s->fail_at_line) {
        frame_src_set_error("test source: told to fail");
        return false;
    }
    for (int i = 0; i < lines; i++, s->line++) {
        for (int x = 0; x < W; x++) {
            int mb = (s->line / 16) * MB_COLS + x / 16;
            uint8_t value = s->fill;
            if (s->spot < 0) {
                s->seed = s->seed * 1664525u + 1013904223u;
                value = (uint8_t)(s->seed >> 24);
            } else if (mb < s->spot) {
                value = s->spot_value;
            }
            *buf++ = value;     /* Y */
            *buf++ = value;     /* U or V */
        }
    }
    return true;
}

static void tsrc_end(frame_src_t *src)
{
    (void)src;
}

static test_src_t test_source(uint8_t fill)
{
    test_src_t s = {
        .base = { .name = "test", .open = tsrc_open, .begin = tsrc_begin, .read = tsrc_read, .end = tsrc_end },
        .fill = fill, .fail_at_line = -1,
    };
    return s;
}

/* ---- A sink that checks what it is given ------------------------------- */

typedef struct {
    video_sink_t base;
    uint8_t *unit;              /* the last unit, whole */
    size_t cap, len, promised;
    bool key;
    int units, keys;
    size_t init_len;
    const uint8_t *init;
    bool ask_key;
    bool nobody;
    bool size_wrong;            /* a unit was not as long as begin() said */
} test_sink_t;

static void tsink_init(video_sink_t *sink, const uint8_t *data, size_t len)
{
    test_sink_t *s = (test_sink_t *)sink;
    if (data != NULL) {         /* NULL: the pipeline is being destroyed */
        s->init = data;
        s->init_len = len;
    }
}

static void tsink_begin(video_sink_t *sink, bool key, size_t total_len)
{
    test_sink_t *s = (test_sink_t *)sink;
    s->key = key;
    s->promised = total_len;
    s->len = 0;
    s->units++;
    s->keys += key ? 1 : 0;
}

static void tsink_write(video_sink_t *sink, const uint8_t *data, size_t len)
{
    test_sink_t *s = (test_sink_t *)sink;
    if (s->len + len <= s->cap) {
        memcpy(s->unit + s->len, data, len);
    }
    s->len += len;
}

static void tsink_end(video_sink_t *sink)
{
    test_sink_t *s = (test_sink_t *)sink;
    if (s->len != s->promised) {
        s->size_wrong = true;
    }
}

static bool tsink_wanted(video_sink_t *sink)
{
    return !((test_sink_t *)sink)->nobody;
}

static bool tsink_key_wanted(video_sink_t *sink)
{
    test_sink_t *s = (test_sink_t *)sink;
    bool ask = s->ask_key;
    s->ask_key = false;
    return ask;
}

/* Room for one whole key picture of the test size (31 KB). */
static test_sink_t *test_sink(void)
{
    test_sink_t *s = calloc(1, sizeof(*s));
    TEST_ASSERT_NOT_NULL(s);
    s->cap = 32768;
    s->unit = malloc(s->cap);
    TEST_ASSERT_NOT_NULL(s->unit);
    s->base.init = tsink_init;
    s->base.begin = tsink_begin;
    s->base.write = tsink_write;
    s->base.end = tsink_end;
    s->base.wanted = tsink_wanted;
    s->base.key_wanted = tsink_key_wanted;
    return s;
}

static void test_sink_free(test_sink_t *s)
{
    free(s->unit);
    free(s);
}

/* Walk the NAL units of the unit the sink holds. Returns how many there
 * are, or -1 if the lengths do not add up or a unit holds a byte sequence
 * that is not allowed inside one (00 00 followed by 00, 01 or 02 - 03 is
 * the escape). *picture_len: the length of the picture, all units together. */
static int walk_picture(const test_sink_t *s, size_t *picture_len)
{
    const uint8_t *p = s->unit + FMP4_FRAGMENT_HEAD;
    size_t left = s->len - FMP4_FRAGMENT_HEAD;
    int count = 0;
    *picture_len = left;
    while (left > 0) {
        if (left < 4) {
            return -1;
        }
        size_t n = be32(p);
        if (n == 0 || n > left - 4) {
            return -1;
        }
        for (size_t i = 0; i + 2 < n; i++) {
            if (p[4 + i] == 0 && p[4 + i + 1] == 0 && p[4 + i + 2] < 3) {
                return -1;
            }
        }
        p += 4 + n;
        left -= 4 + n;
        count++;
    }
    return count;
}

/* ---- h264_ipcm --------------------------------------------------------- */

TEST_CASE("h264: parameter sets for 160x120", "[video]")
{
    h264_t h;
    uint8_t sps[H264_PARAM_MAX], pps[H264_PARAM_MAX];
    /* Baseline profile, level 3.0, 10 x 8 macroblocks, the lowest 8 lines not shown. */
    static const uint8_t want_sps[] = { 0x67, 0x42, 0xC0, 0x1E, 0xDA, 0x0A, 0x11, 0xF9, 0x50 };
    static const uint8_t want_pps[] = { 0x68, 0xCE, 0x3C, 0x80 };

    TEST_ASSERT_TRUE(h264_init(&h, W, H));
    TEST_ASSERT_EQUAL(MB_COLS, h.mb_cols);
    TEST_ASSERT_EQUAL(MB_ROWS, h.mb_rows);
    TEST_ASSERT_EQUAL(sizeof(want_sps), h264_sps(&h, sps));
    TEST_ASSERT_EQUAL_HEX8_ARRAY(want_sps, sps, sizeof(want_sps));
    TEST_ASSERT_EQUAL(sizeof(want_pps), h264_pps(&h, pps));
    TEST_ASSERT_EQUAL_HEX8_ARRAY(want_pps, pps, sizeof(want_pps));

    TEST_ASSERT_FALSE(h264_init(&h, 161, 120));     /* odd width */
    TEST_ASSERT_FALSE(h264_init(&h, 160, 0));
}

TEST_CASE("h264: slice starts and the bits between macroblocks", "[video]")
{
    h264_t h;
    uint8_t out[H264_HEAD_MAX];

    TEST_ASSERT_TRUE(h264_init(&h, W, H));
    h264_begin_picture(&h, true);
    /* Key picture, row 0: NAL header, slice header, "plain samples follow". */
    static const uint8_t key_row0[] = { 0x65, 0xB8, 0x22, 0x83, 0x40 };
    TEST_ASSERT_EQUAL(sizeof(key_row0), h264_slice_head(&h, 0, 0, true, out));
    TEST_ASSERT_EQUAL_HEX8_ARRAY(key_row0, out, sizeof(key_row0));
    static const uint8_t key_between[] = { 0x0D, 0x00 };
    TEST_ASSERT_EQUAL(sizeof(key_between), h264_mb_gap(&h, 0, true, out));
    TEST_ASSERT_EQUAL_HEX8_ARRAY(key_between, out, sizeof(key_between));
    TEST_ASSERT_EQUAL(1, h264_mb_gap(&h, 0, false, out));
    TEST_ASSERT_EQUAL_HEX8(0x80, out[0]);

    /* Every key picture has the same size, known beforehand: before the
     * first picture, during a key picture, and during a picture of changes. */
    size_t slice = h264_key_slice_size(&h, 0);
    TEST_ASSERT_EQUAL(sizeof(key_row0) + MB_COLS * H264_MB_BYTES + (MB_COLS - 1) * 2 + 1, slice);
    size_t first = h264_key_picture_size(&h);
    TEST_ASSERT_EQUAL(30951, first);
    h264_t fresh;
    TEST_ASSERT_TRUE(h264_init(&fresh, W, H));
    TEST_ASSERT_EQUAL(first, h264_key_picture_size(&fresh));
    h264_begin_picture(&h, true);
    TEST_ASSERT_EQUAL(first, h264_key_picture_size(&h));
    TEST_ASSERT_EQUAL(sizeof(key_row0), h264_slice_head(&h, 0, 0, true, out));  /* the second key picture's start is as long */
    h264_begin_picture(&h, false);
    TEST_ASSERT_EQUAL(first, h264_key_picture_size(&h));
    h264_begin_picture(&h, true);
    TEST_ASSERT_EQUAL(first, h264_key_picture_size(&h));

    /* A picture of changes: a row in which nothing changed is a few bytes. */
    h264_begin_picture(&h, false);
    TEST_ASSERT_EQUAL(1, h.frame_num);
    static const uint8_t nothing_changed[] = { 0x41, 0x0F, 0xE2, 0x28, 0x5C };
    TEST_ASSERT_EQUAL(sizeof(nothing_changed), h264_slice_head(&h, 3, MB_COLS, false, out));
    TEST_ASSERT_EQUAL_HEX8_ARRAY(nothing_changed, out, sizeof(nothing_changed));
    /* Two macroblocks skipped, then one sent; later one sent right after another. */
    static const uint8_t after_two[] = { 0x41, 0xE2, 0x29, 0x87, 0xC0 };
    TEST_ASSERT_EQUAL(sizeof(after_two), h264_slice_head(&h, 0, 2, true, out));
    TEST_ASSERT_EQUAL_HEX8_ARRAY(after_two, out, sizeof(after_two));
    TEST_ASSERT_EQUAL(2, h264_mb_gap(&h, 0, true, out));
    TEST_ASSERT_EQUAL_HEX8(0x87, out[0]);
    TEST_ASSERT_EQUAL_HEX8(0xC0, out[1]);
    /* The slice ends with four skipped macroblocks. */
    TEST_ASSERT_EQUAL(1, h264_mb_gap(&h, 4, false, out));
    TEST_ASSERT_EQUAL_HEX8(0x2C, out[0]);

    /* The picture count in the stream wraps at 16. */
    for (int i = 0; i < 15; i++) {
        h264_begin_picture(&h, false);
    }
    TEST_ASSERT_EQUAL(0, h.frame_num);
}

/* ---- fmp4 -------------------------------------------------------------- */

/* Find a box by its path, e.g. "moov/trak/tkhd". Returns its contents. */
static const uint8_t *find_box(const uint8_t *data, size_t len, const char *path, size_t *box_len)
{
    while (len >= 8) {
        size_t size = be32(data);
        if (size < 8 || size > len) {
            return NULL;
        }
        if (memcmp(data + 4, path, 4) == 0) {
            if (path[4] == '\0') {
                *box_len = size - 8;
                return data + 8;
            }
            return find_box(data + 8, size - 8, path + 5, box_len);
        }
        data += size;
        len -= size;
    }
    return NULL;
}

TEST_CASE("fmp4: init segment holds the boxes a player needs", "[video]")
{
    h264_t h;
    uint8_t sps[H264_PARAM_MAX], pps[H264_PARAM_MAX];
    uint8_t *init = malloc(FMP4_INIT_MAX);
    size_t n = 0, total = 0;

    TEST_ASSERT_NOT_NULL(init);
    TEST_ASSERT_TRUE(h264_init(&h, W, H));
    fmp4_config_t cfg = {
        .width = W, .height = H, .timescale = 1000,
        .sps = sps, .sps_len = h264_sps(&h, sps), .pps = pps, .pps_len = h264_pps(&h, pps),
    };
    size_t len = fmp4_init_segment(&cfg, init, FMP4_INIT_MAX);
    TEST_ASSERT_GREATER_THAN(400, len);

    /* The top-level boxes fill the segment exactly: ftyp, then moov. */
    TEST_ASSERT_EQUAL_MEMORY("ftyp", init + 4, 4);
    total = be32(init);
    TEST_ASSERT_EQUAL_MEMORY("moov", init + total + 4, 4);
    total += be32(init + total);
    TEST_ASSERT_EQUAL(len, total);

    const uint8_t *box = find_box(init, len, "moov/mvhd", &n);
    TEST_ASSERT_NOT_NULL(box);
    TEST_ASSERT_EQUAL(1000, be32(box + 12));                /* time units a second */
    box = find_box(init, len, "moov/trak/tkhd", &n);
    TEST_ASSERT_NOT_NULL(box);
    TEST_ASSERT_EQUAL((uint32_t)W << 16, be32(box + n - 8));
    TEST_ASSERT_EQUAL((uint32_t)H << 16, be32(box + n - 4));
    TEST_ASSERT_NOT_NULL(find_box(init, len, "moov/mvex/trex", &n));
    box = find_box(init, len, "moov/trak/mdia/hdlr", &n);
    TEST_ASSERT_NOT_NULL(box);
    TEST_ASSERT_EQUAL_MEMORY("vide", box + 8, 4);

    /* The H.264 parameter sets are in the sample description. */
    box = find_box(init, len, "moov/trak/mdia/minf/stbl/stsd", &n);
    TEST_ASSERT_NOT_NULL(box);
    TEST_ASSERT_EQUAL_MEMORY("avc1", box + 12, 4);
    const uint8_t *avcc = box + 8 + 86;                     /* after the avc1 header and its fixed fields */
    TEST_ASSERT_EQUAL_MEMORY("avcC", avcc + 4, 4);
    TEST_ASSERT_EQUAL_HEX8(0x42, avcc[9]);                  /* Baseline */
    TEST_ASSERT_EQUAL_HEX8(0xFF, avcc[12]);                 /* 4-byte NAL lengths */
    TEST_ASSERT_EQUAL(cfg.sps_len, (avcc[14] << 8) | avcc[15]);
    TEST_ASSERT_EQUAL_MEMORY(sps, avcc + 16, cfg.sps_len);
    TEST_ASSERT_EQUAL_MEMORY(pps, avcc + 16 + cfg.sps_len + 3, cfg.pps_len);

    /* A buffer that is too small is refused, not overrun. */
    TEST_ASSERT_EQUAL(0, fmp4_init_segment(&cfg, init, len - 1));
    cfg.sps = NULL;
    TEST_ASSERT_EQUAL(0, fmp4_init_segment(&cfg, init, FMP4_INIT_MAX));
    free(init);
}

TEST_CASE("fmp4: fragment head describes the picture that follows", "[video]")
{
    uint8_t head[FMP4_FRAGMENT_HEAD];
    size_t n = 0;

    fmp4_fragment_head(head, 7, 0x100000002ull, 200, 30951, true);
    TEST_ASSERT_EQUAL(FMP4_FRAGMENT_HEAD - 8, be32(head));  /* moof, then the 8 bytes that start mdat */
    TEST_ASSERT_EQUAL_MEMORY("moof", head + 4, 4);
    TEST_ASSERT_EQUAL(8 + 30951, be32(head + FMP4_FRAGMENT_HEAD - 8));
    TEST_ASSERT_EQUAL_MEMORY("mdat", head + FMP4_FRAGMENT_HEAD - 4, 4);

    const uint8_t *box = find_box(head, sizeof(head), "moof/mfhd", &n);
    TEST_ASSERT_NOT_NULL(box);
    TEST_ASSERT_EQUAL(7, be32(box + 4));
    box = find_box(head, sizeof(head), "moof/traf/tfdt", &n);
    TEST_ASSERT_NOT_NULL(box);
    TEST_ASSERT_EQUAL(1, be32(box + 4));                    /* the time, upper half */
    TEST_ASSERT_EQUAL(2, be32(box + 8));                    /* lower half */
    box = find_box(head, sizeof(head), "moof/traf/trun", &n);
    TEST_ASSERT_NOT_NULL(box);
    TEST_ASSERT_EQUAL(1, be32(box + 4));                    /* one sample */
    TEST_ASSERT_EQUAL(FMP4_FRAGMENT_HEAD, be32(box + 8));   /* where it starts, counted from moof */
    TEST_ASSERT_EQUAL(200, be32(box + 12));
    TEST_ASSERT_EQUAL(30951, be32(box + 16));
    TEST_ASSERT_EQUAL_HEX32(0x02000000, be32(box + 20));    /* a key picture */

    fmp4_fragment_head(head, 8, 400, 200, 100, false);
    box = find_box(head, sizeof(head), "moof/traf/trun", &n);
    TEST_ASSERT_EQUAL_HEX32(0x01010000, be32(box + 20));    /* not a place to start */
}

/* ---- video_pipeline ---------------------------------------------------- */

TEST_CASE("video: key pictures have the size computed beforehand", "[video]")
{
    test_src_t src = test_source(0);        /* all zero: the worst input for H.264's reserved byte sequences */
    test_sink_t *sink = test_sink();
    h264_t h;
    size_t picture = 0;

    const video_config_t cfg = { .src = &src.base, .sink = &sink->base, .skip = false };
    video_pipeline_t *video = video_pipeline_create(&cfg);
    TEST_ASSERT_NOT_NULL_MESSAGE(video, video_last_error());
    TEST_ASSERT_GREATER_THAN(400, sink->init_len);
    TEST_ASSERT_EQUAL_MEMORY("ftyp", sink->init + 4, 4);

    TEST_ASSERT_TRUE(h264_init(&h, W, H));
    for (int i = 0; i < 3; i++) {
        src.spot = (i == 2) ? -1 : 0;       /* the third frame is noise */
        TEST_ASSERT_EQUAL(VIDEO_PICTURE, video_pipeline_step(video));
        TEST_ASSERT_TRUE(sink->key);
        TEST_ASSERT_FALSE(sink->size_wrong);
        TEST_ASSERT_EQUAL(FMP4_FRAGMENT_HEAD + h264_key_picture_size(&h), sink->len);
        TEST_ASSERT_EQUAL(MB_ROWS, walk_picture(sink, &picture));
        TEST_ASSERT_EQUAL(be32(sink->unit + FMP4_FRAGMENT_HEAD - 8), 8 + picture);
    }
    TEST_ASSERT_EQUAL(3, sink->units);

    video_stats_t stats;
    video_pipeline_get_stats(video, &stats);
    TEST_ASSERT_EQUAL(3, stats.pictures);
    TEST_ASSERT_EQUAL(3, stats.key_pictures);
    TEST_ASSERT_EQUAL(3 * sink->len, stats.bytes);
    video_pipeline_destroy(video);
    test_sink_free(sink);
}

TEST_CASE("video: only what changed is sent between key pictures", "[video]")
{
    test_src_t src = test_source(100);
    test_sink_t *sink = test_sink();
    size_t picture = 0, nothing = 0;
    video_stats_t stats;

    const video_config_t cfg = { .src = &src.base, .sink = &sink->base, .skip = true, .key_interval = 6 };
    video_pipeline_t *video = video_pipeline_create(&cfg);
    TEST_ASSERT_NOT_NULL_MESSAGE(video, video_last_error());

    /* 1: the first picture is a key picture. */
    TEST_ASSERT_EQUAL(VIDEO_PICTURE, video_pipeline_step(video));
    TEST_ASSERT_TRUE(sink->key);

    /* 2: the same frame again: a picture of a few bytes for each row. */
    TEST_ASSERT_EQUAL(VIDEO_PICTURE, video_pipeline_step(video));
    TEST_ASSERT_FALSE(sink->key);
    TEST_ASSERT_EQUAL(MB_ROWS, walk_picture(sink, &nothing));
    TEST_ASSERT_LESS_THAN(MB_ROWS * 12, nothing);

    /* 3: three macroblocks differ: they are sent, and nothing else. */
    src.spot = 3;
    src.spot_value = 200;
    TEST_ASSERT_EQUAL(VIDEO_PICTURE, video_pipeline_step(video));
    TEST_ASSERT_FALSE(sink->key);
    TEST_ASSERT_EQUAL(MB_ROWS, walk_picture(sink, &picture));
    TEST_ASSERT_GREATER_OR_EQUAL(nothing + 3 * H264_MB_BYTES, picture);
    TEST_ASSERT_LESS_THAN(nothing + 3 * H264_MB_BYTES + 16, picture);
    video_pipeline_get_stats(video, &stats);
    TEST_ASSERT_EQUAL(3, stats.parts_sent);
    TEST_ASSERT_EQUAL(2 * MB_COLS * MB_ROWS - 3, stats.parts_skipped);

    /* 4: unchanged again: the three are not sent a second time. */
    TEST_ASSERT_EQUAL(VIDEO_PICTURE, video_pipeline_step(video));
    TEST_ASSERT_EQUAL(MB_ROWS, walk_picture(sink, &picture));
    TEST_ASSERT_EQUAL(nothing, picture);

    /* 5: a new viewer needs a key picture, whatever changed. */
    sink->ask_key = true;
    TEST_ASSERT_EQUAL(VIDEO_PICTURE, video_pipeline_step(video));
    TEST_ASSERT_TRUE(sink->key);

    /* 6 to 10: pictures of changes; 11: a key picture, because key_interval is 6. */
    for (int i = 0; i < 5; i++) {
        TEST_ASSERT_EQUAL(VIDEO_PICTURE, video_pipeline_step(video));
        TEST_ASSERT_FALSE(sink->key);
    }
    TEST_ASSERT_EQUAL(VIDEO_PICTURE, video_pipeline_step(video));
    TEST_ASSERT_TRUE(sink->key);
    TEST_ASSERT_FALSE(sink->size_wrong);

    video_pipeline_destroy(video);
    test_sink_free(sink);
}

TEST_CASE("video: more changes than the buffer holds are spread out", "[video]")
{
    test_src_t src = test_source(100);
    test_sink_t *sink = test_sink();
    size_t picture = 0;
    video_stats_t stats;

    /* Room for about 9 changed macroblocks. */
    const video_config_t cfg = { .src = &src.base, .sink = &sink->base, .skip = true, .skip_buffer = 4000 };
    video_pipeline_t *video = video_pipeline_create(&cfg);
    TEST_ASSERT_NOT_NULL_MESSAGE(video, video_last_error());
    TEST_ASSERT_EQUAL(VIDEO_PICTURE, video_pipeline_step(video));
    TEST_ASSERT_EQUAL(VIDEO_PICTURE, video_pipeline_step(video));
    TEST_ASSERT_FALSE(sink->key);

    /* 40 macroblocks change at once: the picture stays inside the buffer ... */
    src.spot = 40;
    src.spot_value = 50;
    TEST_ASSERT_EQUAL(VIDEO_PICTURE, video_pipeline_step(video));
    TEST_ASSERT_FALSE(sink->key);
    TEST_ASSERT_EQUAL(MB_ROWS, walk_picture(sink, &picture));
    TEST_ASSERT_LESS_OR_EQUAL(4000, picture);
    video_pipeline_get_stats(video, &stats);
    TEST_ASSERT_GREATER_THAN(5, stats.parts_sent);
    TEST_ASSERT_EQUAL(40, stats.parts_sent + stats.parts_held);

    /* ... and the next one is a key picture, which brings the rest. */
    TEST_ASSERT_EQUAL(VIDEO_PICTURE, video_pipeline_step(video));
    TEST_ASSERT_TRUE(sink->key);
    TEST_ASSERT_FALSE(sink->size_wrong);

    video_pipeline_destroy(video);
    test_sink_free(sink);
}

TEST_CASE("video: a source that fails mid-frame still gives a complete picture", "[video]")
{
    test_src_t src = test_source(100);
    test_sink_t *sink = test_sink();
    size_t picture = 0;
    h264_t h;

    const video_config_t cfg = { .src = &src.base, .sink = &sink->base, .skip = true };
    video_pipeline_t *video = video_pipeline_create(&cfg);
    TEST_ASSERT_NOT_NULL_MESSAGE(video, video_last_error());
    TEST_ASSERT_TRUE(h264_init(&h, W, H));

    /* Nobody watching: no frame is taken. */
    sink->nobody = true;
    TEST_ASSERT_EQUAL(VIDEO_IDLE, video_pipeline_step(video));
    TEST_ASSERT_EQUAL(0, src.frames);
    sink->nobody = false;

    /* The source stops after 48 lines: the picture was promised, so it is completed. */
    src.fail_at_line = 48;
    TEST_ASSERT_EQUAL(VIDEO_NO_FRAME, video_pipeline_step(video));
    TEST_ASSERT_FALSE(sink->size_wrong);
    TEST_ASSERT_EQUAL(FMP4_FRAGMENT_HEAD + h264_key_picture_size(&h), sink->len);
    TEST_ASSERT_EQUAL(MB_ROWS, walk_picture(sink, &picture));

    /* The source works again: a key picture replaces the damaged one. */
    src.fail_at_line = -1;
    TEST_ASSERT_EQUAL(VIDEO_PICTURE, video_pipeline_step(video));
    TEST_ASSERT_TRUE(sink->key);

    video_pipeline_destroy(video);
    test_sink_free(sink);
}

TEST_CASE("video: no memory is lost by creating and destroying a pipeline", "[video]")
{
    test_src_t src = test_source(100);
    test_sink_t *sink = test_sink();
    const video_config_t cfg = { .src = &src.base, .sink = &sink->base, .skip = true };

    video_pipeline_t *video = video_pipeline_create(&cfg);      /* first use may allocate once for good */
    TEST_ASSERT_NOT_NULL(video);
    video_pipeline_destroy(video);

    diag_heap_t before, after;
    diag_get_heap(&before);
    for (int i = 0; i < 5; i++) {
        video = video_pipeline_create(&cfg);
        TEST_ASSERT_NOT_NULL(video);
        TEST_ASSERT_EQUAL(VIDEO_PICTURE, video_pipeline_step(video));
        video_pipeline_destroy(video);
    }
    diag_get_heap(&after);
    TEST_ASSERT_UINT32_WITHIN(64, before.free, after.free);
    test_sink_free(sink);
}

/* ---- video_pipeline with the compressed codec -------------------------- */

#define NAL_TYPE_SLICE      1       /* a picture that builds on the one before */
#define NAL_TYPE_KEY_SLICE  5       /* a key picture */

static uint32_t heap_free_now(void)
{
    diag_heap_t heap;
    diag_get_heap(&heap);
    return (uint32_t)heap.free;
}

/* One step that must give a picture: a single NAL unit of the kind that
 * goes with `key`, of the size the sink was told. Returns the picture's
 * length (the unit and the 4 bytes of its length). */
static size_t coded_step(video_pipeline_t *video, test_sink_t *sink, bool key)
{
    size_t picture = 0;
    TEST_ASSERT_EQUAL(VIDEO_PICTURE, video_pipeline_step(video));
    TEST_ASSERT_EQUAL(key, sink->key);
    TEST_ASSERT_FALSE(sink->size_wrong);
    TEST_ASSERT_LESS_OR_EQUAL(sink->cap, sink->len);
    TEST_ASSERT_EQUAL(1, walk_picture(sink, &picture));
    TEST_ASSERT_EQUAL(be32(sink->unit + FMP4_FRAGMENT_HEAD - 8), 8 + picture);
    TEST_ASSERT_EQUAL(key ? NAL_TYPE_KEY_SLICE : NAL_TYPE_SLICE, sink->unit[FMP4_FRAGMENT_HEAD + 4] & 0x1F);
    return picture;
}

TEST_CASE("video: compressed pictures have the size the sink was told", "[video]")
{
    test_src_t src = test_source(100);
    test_sink_t *sink = test_sink();
    video_stats_t stats;
    size_t total = 0;

    const video_config_t cfg = {
        .src = &src.base, .sink = &sink->base, .skip = true, .key_interval = 6,
        .codec = VIDEO_CODEC_H264, .qp = 30,
    };
    video_pipeline_t *video = video_pipeline_create(&cfg);
    TEST_ASSERT_NOT_NULL_MESSAGE(video, video_last_error());
    TEST_ASSERT_GREATER_THAN(400, sink->init_len);
    TEST_ASSERT_EQUAL_MEMORY("ftyp", sink->init + 4, 4);

    /* 1: the first picture is a key picture. */
    coded_step(video, sink, true);
    total += sink->len;

    /* 2 to 4: the frame changes in ways that compress well, badly (noise), and not at all (all zero). */
    src.spot = 30;
    src.spot_value = 200;
    coded_step(video, sink, false);
    total += sink->len;
    src.spot = -1;
    coded_step(video, sink, false);
    total += sink->len;
    src.spot = 0;
    src.fill = 0;
    coded_step(video, sink, false);
    total += sink->len;

    /* 5: a new viewer needs a key picture, whatever changed. */
    sink->ask_key = true;
    coded_step(video, sink, true);
    total += sink->len;

    /* 6 to 10: pictures that build on it; 11: a key picture, because key_interval is 6. */
    for (int i = 0; i < 5; i++) {
        src.fill = (uint8_t)(40 * i);
        coded_step(video, sink, false);
        total += sink->len;
    }
    coded_step(video, sink, true);
    total += sink->len;

    video_pipeline_get_stats(video, &stats);
    TEST_ASSERT_EQUAL(11, sink->units);
    TEST_ASSERT_EQUAL(11, stats.pictures);
    TEST_ASSERT_EQUAL(3, stats.key_pictures);
    TEST_ASSERT_EQUAL(3, sink->keys);
    TEST_ASSERT_EQUAL(total, stats.bytes);
    TEST_ASSERT_EQUAL(sink->len - FMP4_FRAGMENT_HEAD, stats.last_bytes);
    TEST_ASSERT_EQUAL(VIDEO_CODEC_H264, stats.codec);
    TEST_ASSERT_EQUAL(30, stats.last_qp);
    /* Every macroblock of every picture was sent or left out. */
    TEST_ASSERT_EQUAL(11 * MB_COLS * MB_ROWS, stats.parts_sent + stats.parts_skipped);
    TEST_ASSERT_EQUAL(0, stats.source_failures);

    video_pipeline_destroy(video);
    test_sink_free(sink);
}

TEST_CASE("video: a still picture compresses to far less than the plain codec sends", "[video]")
{
    test_src_t src = test_source(100);
    test_sink_t *sink = test_sink();
    video_stats_t stats, before;
    h264_t h;

    /* A picture of two flat areas. */
    src.spot = 30;
    src.spot_value = 200;
    const video_config_t cfg = { .src = &src.base, .sink = &sink->base, .skip = true, .codec = VIDEO_CODEC_H264 };
    video_pipeline_t *video = video_pipeline_create(&cfg);
    TEST_ASSERT_NOT_NULL_MESSAGE(video, video_last_error());
    TEST_ASSERT_TRUE(h264_init(&h, W, H));

    /* The key picture: the plain codec's is 31 KB whatever it shows. */
    size_t key = coded_step(video, sink, true);
    TEST_ASSERT_LESS_THAN(h264_key_picture_size(&h) / 20, key);

    /* The same frame again and again: soon nothing is sent at all. */
    for (int i = 0; i < 4; i++) {
        coded_step(video, sink, false);
    }
    video_pipeline_get_stats(video, &before);
    size_t nothing = coded_step(video, sink, false);
    TEST_ASSERT_LESS_THAN(32, nothing);
    video_pipeline_get_stats(video, &stats);
    TEST_ASSERT_EQUAL(before.parts_sent, stats.parts_sent);
    TEST_ASSERT_EQUAL(before.parts_skipped + MB_COLS * MB_ROWS, stats.parts_skipped);

    /* Three macroblocks change: the plain codec would send their 3 * 384 samples. */
    src.spot = 33;
    size_t changed = coded_step(video, sink, false);
    TEST_ASSERT_GREATER_THAN(nothing, changed);
    TEST_ASSERT_LESS_THAN(3 * H264_MB_BYTES / 4, changed);
    video_pipeline_get_stats(video, &stats);
    TEST_ASSERT_GREATER_OR_EQUAL(before.parts_sent + 3, stats.parts_sent);
    TEST_ASSERT_EQUAL(7 * MB_COLS * MB_ROWS, stats.parts_sent + stats.parts_skipped);
    TEST_ASSERT_EQUAL(0, stats.parts_held);

    video_pipeline_destroy(video);
    test_sink_free(sink);
}

TEST_CASE("video: a compressed picture never outgrows its buffer", "[video]")
{
    test_src_t src = test_source(100);
    test_sink_t *sink = test_sink();
    video_stats_t stats;

    /* Noise does not compress: no picture of it fits 600 bytes. */
    src.spot = -1;
    const video_config_t cfg = {
        .src = &src.base, .sink = &sink->base, .skip = true, .codec = VIDEO_CODEC_H264, .picture_buffer = 600,
    };
    video_pipeline_t *video = video_pipeline_create(&cfg);
    TEST_ASSERT_NOT_NULL_MESSAGE(video, video_last_error());
    for (int i = 0; i < 4; i++) {
        size_t picture = coded_step(video, sink, i == 0);
        TEST_ASSERT_LESS_OR_EQUAL(600, picture);
    }
    video_pipeline_get_stats(video, &stats);
    TEST_ASSERT_GREATER_THAN(0, stats.parts_held);      /* written in their shortest form */
    TEST_ASSERT_EQUAL(4 * MB_COLS * MB_ROWS, stats.parts_sent + stats.parts_skipped);
    video_pipeline_destroy(video);

    /* Settings that cannot work are refused, with a reason. */
    video_config_t bad = cfg;
    bad.qp = 5;
    TEST_ASSERT_NULL(video_pipeline_create(&bad));
    TEST_ASSERT_NOT_EQUAL(0, strlen(video_last_error()));
    bad = cfg;
    bad.codec = 7;
    TEST_ASSERT_NULL(video_pipeline_create(&bad));
    test_sink_free(sink);
}

TEST_CASE("video: compressed, a source that fails mid-frame still gives a complete picture", "[video]")
{
    test_src_t src = test_source(100);
    test_sink_t *sink = test_sink();
    video_stats_t stats;

    const video_config_t cfg = { .src = &src.base, .sink = &sink->base, .skip = true, .codec = VIDEO_CODEC_H264 };
    video_pipeline_t *video = video_pipeline_create(&cfg);
    TEST_ASSERT_NOT_NULL_MESSAGE(video, video_last_error());

    /* Nobody watching: no frame is taken. */
    sink->nobody = true;
    TEST_ASSERT_EQUAL(VIDEO_IDLE, video_pipeline_step(video));
    TEST_ASSERT_EQUAL(0, src.frames);
    sink->nobody = false;
    coded_step(video, sink, true);
    coded_step(video, sink, false);

    /* The source stops after 48 lines: the rest of the picture is grey, and it is a whole picture. */
    size_t picture = 0;
    src.fail_at_line = 48;
    TEST_ASSERT_EQUAL(VIDEO_NO_FRAME, video_pipeline_step(video));
    TEST_ASSERT_EQUAL(3, sink->units);
    TEST_ASSERT_FALSE(sink->key);
    TEST_ASSERT_FALSE(sink->size_wrong);
    TEST_ASSERT_EQUAL(1, walk_picture(sink, &picture));

    /* The source works again: a key picture replaces the damaged one. */
    src.fail_at_line = -1;
    coded_step(video, sink, true);
    video_pipeline_get_stats(video, &stats);
    TEST_ASSERT_EQUAL(1, stats.source_failures);
    TEST_ASSERT_EQUAL(4, stats.pictures);
    TEST_ASSERT_EQUAL(2, stats.key_pictures);

    video_pipeline_destroy(video);
    test_sink_free(sink);
}

TEST_CASE("video: the compressed codec keeps the last picture only where it has the memory", "[video]")
{
    test_src_t src = test_source(100);
    test_sink_t *sink = test_sink();
    video_config_t cfg = { .src = &src.base, .sink = &sink->base, .skip = true, .codec = VIDEO_CODEC_H264 };

    video_pipeline_t *video = video_pipeline_create(&cfg);      /* first use may allocate once for good */
    TEST_ASSERT_NOT_NULL_MESSAGE(video, video_last_error());
    video_pipeline_destroy(video);

    /* 160 x 120: the last picture (31 KB) is within the 48000 bytes the
     * encoder may take. With 16 lines of the source and the buffer for a
     * picture that is about 46 KB. */
    uint32_t before = heap_free_now();
    video = video_pipeline_create(&cfg);
    TEST_ASSERT_NOT_NULL_MESSAGE(video, video_last_error());
    uint32_t taken = before - heap_free_now();
    TEST_ASSERT_GREATER_THAN(40000, taken);
    TEST_ASSERT_LESS_THAN(50000, taken);
    coded_step(video, sink, true);
    video_pipeline_destroy(video);
    TEST_ASSERT_UINT32_WITHIN(64, before, heap_free_now());

    /* Allowed less than that, the encoder works without the last picture: about 17 KB in all. */
    cfg.encoder_memory = 20000;
    video = video_pipeline_create(&cfg);
    TEST_ASSERT_NOT_NULL_MESSAGE(video, video_last_error());
    taken = before - heap_free_now();
    TEST_ASSERT_GREATER_THAN(12000, taken);
    TEST_ASSERT_LESS_THAN(20000, taken);
    coded_step(video, sink, true);
    coded_step(video, sink, false);
    video_pipeline_destroy(video);

    /* Allowed less than it needs even so: refused. */
    cfg.encoder_memory = 1000;
    TEST_ASSERT_NULL(video_pipeline_create(&cfg));
    TEST_ASSERT_NOT_EQUAL(0, strlen(video_last_error()));
    TEST_ASSERT_UINT32_WITHIN(64, before, heap_free_now());

    /* 320 x 240: with the last picture the encoder would need 118 KB, so
     * it works without: about 45 KB in all, most of it the buffer for a
     * picture and the 16 lines of the source. */
    frame_src_t *large = frame_src_synth(320, 240, 20);
    TEST_ASSERT_NOT_NULL(large);
    cfg.src = large;
    cfg.encoder_memory = 0;
    before = heap_free_now();
    video = video_pipeline_create(&cfg);
    TEST_ASSERT_NOT_NULL_MESSAGE(video, video_last_error());
    taken = before - heap_free_now();
    TEST_ASSERT_GREATER_THAN(35000, taken);
    TEST_ASSERT_LESS_THAN(55000, taken);
    coded_step(video, sink, true);
    coded_step(video, sink, false);
    coded_step(video, sink, false);
    video_stats_t stats;
    video_pipeline_get_stats(video, &stats);
    TEST_ASSERT_EQUAL(3 * 20 * 15, stats.parts_sent + stats.parts_skipped);
    TEST_ASSERT_GREATER_THAN(20 * 15, stats.parts_skipped);     /* the pattern is mostly still */
    video_pipeline_destroy(video);
    TEST_ASSERT_UINT32_WITHIN(64, before, heap_free_now());
    large->close(large);
    test_sink_free(sink);
}

TEST_CASE("video: no memory is lost by creating and destroying a compressing pipeline", "[video]")
{
    test_src_t src = test_source(100);
    test_sink_t *sink = test_sink();
    const video_config_t cfg = { .src = &src.base, .sink = &sink->base, .skip = true, .codec = VIDEO_CODEC_H264 };

    video_pipeline_t *video = video_pipeline_create(&cfg);      /* first use may allocate once for good */
    TEST_ASSERT_NOT_NULL(video);
    video_pipeline_destroy(video);

    diag_heap_t before, after;
    diag_get_heap(&before);
    for (int i = 0; i < 5; i++) {
        video = video_pipeline_create(&cfg);
        TEST_ASSERT_NOT_NULL(video);
        TEST_ASSERT_EQUAL(VIDEO_PICTURE, video_pipeline_step(video));
        TEST_ASSERT_EQUAL(VIDEO_PICTURE, video_pipeline_step(video));
        video_pipeline_destroy(video);
    }
    diag_get_heap(&after);
    TEST_ASSERT_UINT32_WITHIN(64, before.free, after.free);
    test_sink_free(sink);
}

/* ---- frame_src --------------------------------------------------------- */

TEST_CASE("frame_src: test pattern keeps its rate and moves between frames", "[video]")
{
    frame_src_t *src = frame_src_synth(W, H, 10);
    frame_info_t info;
    uint32_t t1 = 0, t2 = 0, t3 = 0;
    uint8_t *a = malloc(16 * W * 2), *b = malloc(16 * W * 2);

    TEST_ASSERT_NOT_NULL(src);
    TEST_ASSERT_NOT_NULL(a);
    TEST_ASSERT_NOT_NULL(b);
    TEST_ASSERT_TRUE(src->open(src, &info));
    TEST_ASSERT_EQUAL(W, info.width);
    TEST_ASSERT_EQUAL(H, info.height);
    TEST_ASSERT_EQUAL(10, info.fps);

    /* Lines 48 to 63 cross the moving square. */
    TEST_ASSERT_TRUE(src->begin(src, &t1));
    for (int y = 0; y < 64; y += 16) {
        TEST_ASSERT_TRUE(src->read(src, a, 16));
    }
    src->end(src);
    TEST_ASSERT_TRUE(src->begin(src, &t2));
    for (int y = 0; y < 64; y += 16) {
        TEST_ASSERT_TRUE(src->read(src, b, 16));
    }
    TEST_ASSERT_TRUE(memcmp(a, b, 16 * W * 2) != 0);        /* the square has moved */
    TEST_ASSERT_TRUE(src->read(src, b, 16));
    TEST_ASSERT_TRUE(src->read(src, b, 16));
    TEST_ASSERT_TRUE(src->read(src, b, 16));
    TEST_ASSERT_TRUE(src->read(src, b, 8));                 /* the last 8 of 120 lines */
    TEST_ASSERT_FALSE(src->read(src, b, 1));                /* there are no more */
    src->end(src);
    TEST_ASSERT_TRUE(src->begin(src, &t3));
    src->end(src);
    TEST_ASSERT_UINT32_WITHIN(15, 100, t2 - t1);
    TEST_ASSERT_UINT32_WITHIN(15, 100, t3 - t2);

    src->close(src);
    free(a);
    free(b);

    TEST_ASSERT_NULL(frame_src_synth(W + 1, H, 5));         /* odd width */
    TEST_ASSERT_NULL(frame_src_camera(NULL, 160, 120, 5));  /* no camera given */
    TEST_ASSERT_NOT_EQUAL(0, strlen(frame_src_last_error()));
    TEST_ASSERT_NULL(frame_src_http("ftp://example"));
}

/* ---- stream_http: the stream as a player gets it ----------------------- */

static volatile bool s_run;
static volatile bool s_running;

static void pipeline_task(void *arg)
{
    video_pipeline_t *video = arg;
    while (s_run) {
        if (video_pipeline_step(video) != VIDEO_PICTURE) {
            osal_sleep_ms(20);
        }
    }
    s_running = false;
}

/* Read exactly len bytes of the reply body. */
static bool read_exact(http_client_t *c, uint8_t *buf, size_t len)
{
    while (len > 0) {
        int n = http_client_read(c, buf, len);
        if (n <= 0) {
            return false;
        }
        buf += n;
        len -= (size_t)n;
    }
    return true;
}

TEST_CASE("stream: a player gets the init segment, then a key picture, over HTTP", "[video]")
{
    static const http_route_t routes[] = {
        { "GET", "/stream.mp4", stream_http_handler, NULL },
    };
    const http_server_config_t server_cfg = {
        .routes = routes, .route_count = 1, .port = 18090, .max_connections = 3, .timeout_ms = 2000,
    };
    frame_src_t *src = frame_src_synth(W, H, 20);
    video_sink_t *sink = stream_http_sink();
    h264_t h;
    uint8_t *buf = malloc(1024);
    http_response_t resp;
    char value[32];

    TEST_ASSERT_NOT_NULL(src);
    TEST_ASSERT_NOT_NULL(sink);
    TEST_ASSERT_NOT_NULL(buf);
    TEST_ASSERT_TRUE(net_stack_init());         /* 127.0.0.1 works without Wi-Fi */
    TEST_ASSERT_TRUE(h264_init(&h, W, H));
    const video_config_t cfg = { .src = src, .sink = sink, .skip = true };
    video_pipeline_t *video = video_pipeline_create(&cfg);
    TEST_ASSERT_NOT_NULL_MESSAGE(video, video_last_error());
    http_server_t *server = http_server_start(&server_cfg);
    TEST_ASSERT_NOT_NULL_MESSAGE(server, net_last_error());
    s_run = true;
    s_running = true;
    TEST_ASSERT_NOT_NULL(osal_task_create("video_test", pipeline_task, video, 6144, 5, OSAL_CORE_ANY));

    TEST_ASSERT_EQUAL(0, stream_http_viewers());
    http_client_t *c = http_client_open("http://127.0.0.1:18090", 5000);
    TEST_ASSERT_NOT_NULL(c);
    const http_request_t req = { .url = "/stream.mp4" };
    TEST_ASSERT_TRUE(http_client_request(c, &req, &resp));
    TEST_ASSERT_EQUAL(200, resp.status);
    TEST_ASSERT_EQUAL(-1, resp.content_length);             /* no end in sight */
    TEST_ASSERT_TRUE(http_client_header(c, "Content-Type", value, sizeof(value)));
    TEST_ASSERT_EQUAL_STRING("video/mp4", value);
    TEST_ASSERT_FALSE(http_client_header(c, "Transfer-Encoding", value, sizeof(value)));

    /* The file starts with ftyp and moov ... */
    TEST_ASSERT_TRUE(read_exact(c, buf, 8));
    TEST_ASSERT_EQUAL_MEMORY("ftyp", buf + 4, 4);
    size_t n = be32(buf) - 8;
    TEST_ASSERT_TRUE(read_exact(c, buf, n + 8));
    TEST_ASSERT_EQUAL_MEMORY("moov", buf + n + 4, 4);
    n = be32(buf + n) - 8;
    TEST_ASSERT_LESS_THAN(1024, n);
    TEST_ASSERT_TRUE(read_exact(c, buf, n));

    /* ... then comes a fragment with a key picture of the known size ... */
    TEST_ASSERT_TRUE(read_exact(c, buf, FMP4_FRAGMENT_HEAD));
    TEST_ASSERT_EQUAL_MEMORY("moof", buf + 4, 4);
    TEST_ASSERT_EQUAL_MEMORY("mdat", buf + FMP4_FRAGMENT_HEAD - 4, 4);
    size_t picture = be32(buf + FMP4_FRAGMENT_HEAD - 8) - 8;
    TEST_ASSERT_EQUAL(h264_key_picture_size(&h), picture);
    TEST_ASSERT_EQUAL(1, stream_http_viewers());
    while (picture > 0) {
        size_t part = picture < 1024 ? picture : 1024;
        TEST_ASSERT_TRUE(read_exact(c, buf, part));
        picture -= part;
    }
    /* ... and the next fragment follows it directly. */
    TEST_ASSERT_TRUE(read_exact(c, buf, FMP4_FRAGMENT_HEAD));
    TEST_ASSERT_EQUAL_MEMORY("moof", buf + 4, 4);

    /* The player leaves: its place is given back within a few pictures. */
    http_client_close(c);
    for (int i = 0; i < 100 && stream_http_viewers() > 0; i++) {
        osal_sleep_ms(50);
    }
    TEST_ASSERT_EQUAL(0, stream_http_viewers());

    s_run = false;
    for (int i = 0; i < 100 && s_running; i++) {
        osal_sleep_ms(20);
    }
    TEST_ASSERT_FALSE(s_running);
    http_server_stop(server);
    video_pipeline_destroy(video);
    src->close(src);
    free(buf);
}

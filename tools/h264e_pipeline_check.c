/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/* h264e_pipeline_check: runs the video pipeline of components/video on a
 * computer, from the test pattern to a .mp4 file.
 *
 * tools/h264e_pipeline_check.py builds this file together with the
 * pipeline, fmp4, h264_ipcm and the test pattern of frame_src, and runs
 * it; see there. This file takes h264e.c in as a part of itself, to get
 * at the encoder's test hook (H264E_PROBE), and stands in for the parts
 * of the board that the others need:
 *
 *   - the clock (osal_time_ms, osal_sleep_ms): one that moves only when
 *     somebody sleeps or is said to have worked, so a run takes no time
 *     and gives the same file every time;
 *   - the frame source: the test pattern, or frames from a file, with a
 *     copy of every frame the pipeline was given written to a file as raw
 *     YUYV, and on request noise on every sample or a failure in the
 *     middle of a frame;
 *   - the sink: the init segment and every unit go into the .mp4 file,
 *     and it is checked that each unit has the size that was announced;
 *   - malloc: the build gives it another name in every file but this
 *     one, so that what the pipeline takes can be counted.
 *
 * It writes one line for each picture on the standard output, the
 * pipeline's counters at the end, and for the compressed codec the
 * pictures a decoder must show, as raw 4:2:0 (all luma, then Cb, then
 * Cr), put together from what the encoder reports of every macroblock it
 * sends.
 *
 * Usage: h264e_pipeline_check OUT.mp4 SOURCE.yuyv SHOWN.yuv WIDTH HEIGHT [name=value ...]
 *   pictures=60  how many to make
 *   fps=5        frames a second of the source
 *   from=FILE    take the frames from this file of raw YUYV, not from the
 *                test pattern
 *   codec=1 skip=1 threshold=0 key=0 qp=0 bytes=0 memory=0 buffer=0 skip_buffer=0
 *                video_config_t: codec, skip, threshold, key_interval, qp,
 *                picture_bytes, encoder_memory, picture_buffer, skip_buffer
 *   ask=-1       the sink asks for a key picture before this picture
 *   idle=-1      nobody watches for three steps before this picture, then
 *                a viewer comes
 *   fail=-1      the source fails in this frame, from line fail_line=48 on
 *   noise=0      add this much noise to every sample of the source
 *   work=40      milliseconds the clock moves for each picture
 *
 * Exit status: 0 if all went as told, 3 if the pipeline refused the
 * settings (its reason is on the standard output), 1 or 2 otherwise.
 */

/* Here malloc is malloc. */
#undef malloc
#undef calloc
#undef free

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define H264E_PROBE h264e_pipeline_check_probe
#include "../components/h264e/h264e.c"

#include "fmp4.h"
#include "frame_src.h"
#include "osal.h"
#include "video_pipeline.h"

/* ---- Memory: what the other files call when they say malloc ------------ */

void *h264e_pipeline_check_malloc(size_t bytes);
void *h264e_pipeline_check_calloc(size_t count, size_t bytes);
void h264e_pipeline_check_free(void *block);

#define BLOCKS 64

static struct {
    void *at;
    size_t bytes;
} s_blocks[BLOCKS];
static size_t s_taken;              /* bytes in blocks that were not given back */
static int s_block_count;

static void *taken(void *at, size_t bytes)
{
    for (int i = 0; at != NULL && i < BLOCKS; i++) {
        if (s_blocks[i].at == NULL) {
            s_blocks[i].at = at;
            s_blocks[i].bytes = bytes;
            s_taken += bytes;
            s_block_count++;
            return at;
        }
    }
    if (at != NULL) {
        fprintf(stderr, "h264e_pipeline_check: more than %d blocks of memory at once\n", BLOCKS);
        exit(2);
    }
    return at;
}

void *h264e_pipeline_check_malloc(size_t bytes)
{
    return taken(malloc(bytes), bytes);
}

void *h264e_pipeline_check_calloc(size_t count, size_t bytes)
{
    return taken(calloc(count, bytes), count * bytes);
}

void h264e_pipeline_check_free(void *block)
{
    for (int i = 0; block != NULL && i < BLOCKS; i++) {
        if (s_blocks[i].at == block) {
            s_blocks[i].at = NULL;
            s_taken -= s_blocks[i].bytes;
            s_block_count--;
            free(block);
            return;
        }
    }
    if (block != NULL) {
        fprintf(stderr, "h264e_pipeline_check: a block was given back that was not taken\n");
        exit(2);
    }
}

/* ---- The clock --------------------------------------------------------- */

static uint64_t s_now = 1000;

uint64_t osal_time_ms(void)
{
    return s_now;
}

void osal_sleep_ms(uint32_t ms)
{
    s_now += ms;
}

/* ---- What a decoder must show ------------------------------------------ */

static uint8_t *s_shadow[3];        /* luma, Cb, Cr */
static int s_width, s_height;
static int s_reference = -1, s_deblock = -1;    /* how the pipeline set the encoder up; -1: not seen */

void h264e_pipeline_check_probe(const h264e_t *enc, int mb_x, int mb_y, const uint8_t *y, int y_stride,
                                const uint8_t *cb, const uint8_t *cr, int c_stride)
{
    s_reference = enc->cfg.reference ? 1 : 0;
    s_deblock = enc->cfg.deblock ? 1 : 0;
    for (int r = 0; r < 16; r++) {
        memcpy(s_shadow[0] + (size_t)(mb_y * 16 + r) * (size_t)s_width + (size_t)mb_x * 16, y + r * y_stride, 16);
    }
    for (int r = 0; r < 8; r++) {
        size_t at = (size_t)(mb_y * 8 + r) * (size_t)(s_width / 2) + (size_t)mb_x * 8;
        memcpy(s_shadow[1] + at, cb + r * c_stride, 8);
        memcpy(s_shadow[2] + at, cr + r * c_stride, 8);
    }
}

/* ---- A source that reads frames from a file ---------------------------- */

typedef struct {
    frame_src_t base;
    frame_info_t info;
    FILE *in;
    int line;               /* next line of the frame at hand */
    uint64_t due_ms;        /* when the next frame is due */
} file_src_t;

static bool fsrc_open(frame_src_t *src, frame_info_t *info)
{
    file_src_t *f = (file_src_t *)src;
    *info = f->info;
    f->due_ms = osal_time_ms();
    return true;
}

/* At a steady rate, as the test pattern comes (frame_src_synth.c). */
static bool fsrc_begin(frame_src_t *src, uint32_t *time_ms)
{
    file_src_t *f = (file_src_t *)src;
    uint64_t now = osal_time_ms();
    if (now < f->due_ms) {
        osal_sleep_ms((uint32_t)(f->due_ms - now));
        now = f->due_ms;
    }
    f->due_ms = now + 1000u / f->info.fps;
    f->line = 0;
    *time_ms = (uint32_t)now;
    return true;
}

static bool fsrc_read(frame_src_t *src, uint8_t *buf, int lines)
{
    file_src_t *f = (file_src_t *)src;
    size_t bytes = (size_t)lines * f->info.width * 2;
    if (f->line + lines > f->info.height || fread(buf, 1, bytes, f->in) != bytes) {
        frame_src_set_error("h264e_pipeline_check: the file of frames has ended");
        return false;
    }
    f->line += lines;
    return true;
}

/* Lines that were not read are passed over. */
static void fsrc_end(frame_src_t *src)
{
    file_src_t *f = (file_src_t *)src;
    fseek(f->in, (long)(f->info.height - f->line) * f->info.width * 2, SEEK_CUR);
    f->line = f->info.height;
}

static void fsrc_close(frame_src_t *src)
{
    file_src_t *f = (file_src_t *)src;
    fclose(f->in);
    free(f);
}

static frame_src_t *frame_src_file(const char *path, int width, int height, int fps)
{
    file_src_t *f = calloc(1, sizeof(*f));
    FILE *in = fopen(path, "rb");
    if (f == NULL || in == NULL || fps < 1) {
        frame_src_set_error("h264e_pipeline_check: cannot open the file of frames");
        return NULL;
    }
    f->base.name = "file";
    f->base.open = fsrc_open;
    f->base.begin = fsrc_begin;
    f->base.read = fsrc_read;
    f->base.end = fsrc_end;
    f->base.close = fsrc_close;
    f->info.width = (uint16_t)width;
    f->info.height = (uint16_t)height;
    f->info.fps = (uint8_t)fps;
    f->in = in;
    return &f->base;
}

/* ---- The source: frames with a copy of what was handed out ------------- */

typedef struct {
    frame_src_t base;
    frame_src_t *from;      /* the test pattern, or the file */
    frame_info_t info;
    uint8_t *frame;         /* the frame at hand, as the pipeline has it */
    int line;
    long frames;            /* begun */
    long fail_frame;        /* read() fails in this frame (counted from 0) ... */
    int fail_line;          /* ... from this line on */
    long noise;
    uint32_t seed;
    FILE *copy;
} tee_t;

static bool tee_open(frame_src_t *src, frame_info_t *info)
{
    tee_t *t = (tee_t *)src;
    if (!t->from->open(t->from, &t->info)) {
        return false;
    }
    *info = t->info;
    t->frame = malloc((size_t)t->info.width * t->info.height * 2);
    return t->frame != NULL;
}

static bool tee_begin(frame_src_t *src, uint32_t *time_ms)
{
    tee_t *t = (tee_t *)src;
    if (!t->from->begin(t->from, time_ms)) {
        return false;
    }
    /* Lines that do not come are grey in the pipeline (video_pipeline.c, next_strip). */
    memset(t->frame, 0x80, (size_t)t->info.width * t->info.height * 2);
    t->line = 0;
    t->frames++;
    return true;
}

static bool tee_read(frame_src_t *src, uint8_t *buf, int lines)
{
    tee_t *t = (tee_t *)src;
    size_t bytes = (size_t)lines * t->info.width * 2;
    if (t->frames - 1 == t->fail_frame && t->line + lines > t->fail_line) {
        frame_src_set_error("h264e_pipeline_check: the source was told to fail");
        return false;
    }
    if (t->line + lines > t->info.height || !t->from->read(t->from, buf, lines)) {
        return false;
    }
    for (size_t i = 0; t->noise > 0 && i < bytes; i++) {
        t->seed = t->seed * 1664525u + 1013904223u;
        int v = buf[i] + (int)((t->seed >> 16) % (uint32_t)(2 * t->noise + 1)) - (int)t->noise;
        buf[i] = (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
    }
    memcpy(t->frame + (size_t)t->line * t->info.width * 2, buf, bytes);
    t->line += lines;
    return true;
}

static void tee_end(frame_src_t *src)
{
    tee_t *t = (tee_t *)src;
    t->from->end(t->from);
    fwrite(t->frame, 1, (size_t)t->info.width * t->info.height * 2, t->copy);
}

/* ---- The sink: a file -------------------------------------------------- */

typedef struct {
    video_sink_t base;
    FILE *out, *shown;
    bool coded;             /* the compressed codec: write what a decoder must show */
    bool open;              /* between begin() and end() */
    bool key;
    size_t promised, got;
    long units, keys;
    size_t init_len;
    bool nobody, ask_key;
    int wrong;              /* calls that broke the rules of video_sink.h */
} file_sink_t;

static void fsink_init(video_sink_t *sink, const uint8_t *data, size_t len)
{
    file_sink_t *s = (file_sink_t *)sink;
    if (data == NULL) {
        return;             /* the pipeline is being destroyed */
    }
    s->wrong += (s->units != 0 || s->init_len != 0 || len == 0) ? 1 : 0;
    s->init_len = len;
    fwrite(data, 1, len, s->out);
}

static void fsink_begin(video_sink_t *sink, bool key, size_t total_len)
{
    file_sink_t *s = (file_sink_t *)sink;
    s->wrong += (s->open || s->init_len == 0 || total_len <= FMP4_FRAGMENT_HEAD) ? 1 : 0;
    s->open = true;
    s->key = key;
    s->promised = total_len;
    s->got = 0;
}

static void fsink_write(video_sink_t *sink, const uint8_t *data, size_t len)
{
    file_sink_t *s = (file_sink_t *)sink;
    s->wrong += (!s->open || len == 0) ? 1 : 0;
    s->got += len;
    fwrite(data, 1, len, s->out);
}

static void fsink_end(video_sink_t *sink)
{
    file_sink_t *s = (file_sink_t *)sink;
    s->wrong += (!s->open || s->got != s->promised) ? 1 : 0;
    s->open = false;
    printf("picture %ld %s bytes %zu unit %zu\n", s->units, s->key ? "key" : "p", s->promised - FMP4_FRAGMENT_HEAD,
           s->promised);
    s->units++;
    s->keys += s->key ? 1 : 0;
    if (s->coded) {
        /* The decoder shows the picture without the lines added at the bottom. */
        fwrite(s_shadow[0], 1, (size_t)s_width * (size_t)s_height, s->shown);
        fwrite(s_shadow[1], 1, (size_t)(s_width / 2) * (size_t)(s_height / 2), s->shown);
        fwrite(s_shadow[2], 1, (size_t)(s_width / 2) * (size_t)(s_height / 2), s->shown);
    }
}

static bool fsink_wanted(video_sink_t *sink)
{
    return !((file_sink_t *)sink)->nobody;
}

static bool fsink_key_wanted(video_sink_t *sink)
{
    file_sink_t *s = (file_sink_t *)sink;
    bool ask = s->ask_key;
    s->ask_key = false;
    return ask;
}

/* ---- The run ----------------------------------------------------------- */

static long option(int argc, char **argv, const char *name, long otherwise)
{
    size_t len = strlen(name);
    for (int i = 6; i < argc; i++) {
        if (strncmp(argv[i], name, len) == 0 && argv[i][len] == '=') {
            return strtol(argv[i] + len + 1, NULL, 10);
        }
    }
    return otherwise;
}

/* The text after "name=", or NULL. */
static const char *text_option(int argc, char **argv, const char *name)
{
    size_t len = strlen(name);
    for (int i = 6; i < argc; i++) {
        if (strncmp(argv[i], name, len) == 0 && argv[i][len] == '=') {
            return argv[i] + len + 1;
        }
    }
    return NULL;
}

static int fail(const char *what, long picture)
{
    fprintf(stderr, "h264e_pipeline_check: %s at picture %ld\n", what, picture);
    return 1;
}

int main(int argc, char **argv)
{
    if (argc < 6) {
        fprintf(stderr, "usage: h264e_pipeline_check OUT.mp4 SOURCE.yuyv SHOWN.yuv WIDTH HEIGHT [name=value ...]\n");
        return 2;
    }
    s_width = atoi(argv[4]);
    s_height = atoi(argv[5]);
    long pictures = option(argc, argv, "pictures", 60), work = option(argc, argv, "work", 40);
    long ask = option(argc, argv, "ask", -1), idle = option(argc, argv, "idle", -1);
    const char *from = text_option(argc, argv, "from");
    int fps = (int)option(argc, argv, "fps", 5);

    tee_t tee = {
        .base = { .name = "test pattern", .open = tee_open, .begin = tee_begin, .read = tee_read, .end = tee_end },
        .from = from != NULL ? frame_src_file(from, s_width, s_height, fps) : frame_src_synth(s_width, s_height, fps),
        .fail_frame = option(argc, argv, "fail", -1),
        .fail_line = (int)option(argc, argv, "fail_line", 48),
        .noise = option(argc, argv, "noise", 0),
        .seed = 12345,
        .copy = fopen(argv[2], "wb"),
    };
    file_sink_t sink = {
        .base = { .init = fsink_init, .begin = fsink_begin, .write = fsink_write, .end = fsink_end,
                  .wanted = fsink_wanted, .key_wanted = fsink_key_wanted },
        .out = fopen(argv[1], "wb"),
        .shown = fopen(argv[3], "wb"),
        .coded = option(argc, argv, "codec", VIDEO_CODEC_H264) == VIDEO_CODEC_H264,
    };
    size_t coded_luma = (size_t)s_width * (size_t)((s_height + 15) / 16 * 16);
    s_shadow[0] = calloc(coded_luma + coded_luma / 2, 1);
    if (tee.from == NULL || tee.copy == NULL || sink.out == NULL || sink.shown == NULL || s_shadow[0] == NULL) {
        fprintf(stderr, "h264e_pipeline_check: cannot open the files, or no frames of this size: %s\n",
                frame_src_last_error());
        return 2;
    }
    s_shadow[1] = s_shadow[0] + coded_luma;
    s_shadow[2] = s_shadow[1] + coded_luma / 4;

    const video_config_t cfg = {
        .src = &tee.base,
        .sink = &sink.base,
        .skip = option(argc, argv, "skip", 1) != 0,
        .threshold = (uint8_t)option(argc, argv, "threshold", 0),
        .key_interval = (uint16_t)option(argc, argv, "key", 0),
        .skip_buffer = (uint32_t)option(argc, argv, "skip_buffer", 0),
        .codec = (uint8_t)option(argc, argv, "codec", VIDEO_CODEC_H264),
        .qp = (uint8_t)option(argc, argv, "qp", 0),
        .picture_bytes = (uint32_t)option(argc, argv, "bytes", 0),
        .encoder_memory = (uint32_t)option(argc, argv, "memory", 0),
        .picture_buffer = (uint32_t)option(argc, argv, "buffer", 0),
    };
    size_t taken_before = s_taken;
    int blocks_before = s_block_count;
    video_pipeline_t *video = video_pipeline_create(&cfg);
    if (video == NULL) {
        printf("refused %s\n", video_last_error());
        return s_taken == taken_before ? 3 : fail("memory was kept by a pipeline that was refused", 0);
    }
    printf("memory %zu blocks %d\n", s_taken - taken_before, s_block_count - blocks_before);
    printf("init %zu\n", sink.init_len);
    if (sink.init_len == 0) {
        return fail("the sink got no init segment", 0);
    }

    for (long n = 0; n < pictures; n++) {
        if (n == idle) {
            /* Nobody watches: no frame may be taken. Then a viewer comes, as in stream_http.c. */
            long frames = tee.frames;
            sink.nobody = true;
            for (int i = 0; i < 3; i++) {
                if (video_pipeline_step(video) != VIDEO_IDLE || tee.frames != frames || sink.units != n) {
                    return fail("the pipeline worked for nobody", n);
                }
                s_now += 100;
            }
            sink.nobody = false;
            sink.ask_key = true;
        }
        if (n == ask) {
            sink.ask_key = true;
        }
        video_result_t result = video_pipeline_step(video);
        if (result != (n == tee.fail_frame ? VIDEO_NO_FRAME : VIDEO_PICTURE)) {
            return fail("video_pipeline_step did not return what was expected", n);
        }
        if (sink.units != n + 1 || tee.frames != n + 1) {
            return fail("a step did not take one frame and write one picture", n);
        }
        if (sink.wrong != 0) {
            return fail("the sink was not used as video_sink.h says (sizes, order of calls)", n);
        }
        s_now += (uint64_t)work;
    }

    video_stats_t st;
    frame_info_t info;
    video_pipeline_get_stats(video, &st);
    video_pipeline_get_info(video, &info);
    if (sink.coded) {
        printf("encoder reference %d deblock %d\n", s_reference, s_deblock);
    }
    printf("stats pictures %u key_pictures %u bytes %u parts_sent %u parts_skipped %u parts_held %u "
           "source_failures %u last_bytes %u last_qp %u codec %u\n",
           (unsigned)st.pictures, (unsigned)st.key_pictures, (unsigned)st.bytes, (unsigned)st.parts_sent,
           (unsigned)st.parts_skipped, (unsigned)st.parts_held, (unsigned)st.source_failures,
           (unsigned)st.last_bytes, (unsigned)st.last_qp, (unsigned)st.codec);
    if (info.width != s_width || info.height != s_height) {
        return fail("video_pipeline_get_info gave another size", pictures);
    }
    if (st.pictures != (uint32_t)sink.units || st.key_pictures != (uint32_t)sink.keys ||
        st.bytes + sink.init_len != (size_t)ftell(sink.out)) {
        return fail("the counters do not agree with what the sink got", pictures);
    }

    video_pipeline_destroy(video);
    if (s_taken != taken_before || s_block_count != blocks_before) {
        return fail("memory was not given back", pictures);
    }
    tee.from->close(tee.from);
    free(tee.frame);
    free(s_shadow[0]);
    if (fclose(sink.out) != 0 || fclose(sink.shown) != 0 || fclose(tee.copy) != 0) {
        return fail("a file could not be written", pictures);
    }
    return 0;
}

/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/* Runs the tests of app_tests/main/test_h264e.c on a computer (see unity.h
 * here), and writes every stream they make to a directory:
 *
 *   tNN_sMM.h264   the stream, each NAL unit after 00 00 00 01, parameter sets first
 *   tNN_sMM.yuv    the pictures a decoder must show (only if h264e.c was built
 *                  with -DH264E_PROBE=host_probe), as raw 4:2:0
 *   manifest.txt   one line for each stream
 *
 * Usage: host [DIR]      without DIR nothing is written
 */
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "h264e.h"

typedef struct {
    const char *name;
    void (*run)(void);
    int line;
} test_t;

typedef struct {
    h264e_t *enc;
    int test, width, height, coded_height, pictures, lost;
    bool reference, deblock;
    char file[32];
    FILE *h264, *yuv;
    uint8_t *shadow[3];
    uint8_t *out;
} stream_t;

static test_t s_test[64];
static int s_tests, s_now, s_failures;
static jmp_buf s_jump;
static const char *s_dir;
static stream_t s_stream[1024];
static int s_streams;
static bool s_verbose;

void host_register(const char *name, void (*run)(void), int line)
{
    s_test[s_tests++] = (test_t){ .name = name, .run = run, .line = line };
}

void host_fail(int line, const char *message)
{
    printf("FAIL line %d: %s: %s\n", line, s_test[s_now].name, message);
    longjmp(s_jump, 1);
}

void host_fail_values(int line, const char *message, long long expected, long long actual, int hex)
{
    printf(hex ? "FAIL line %d: %s: expected 0x%llX was 0x%llX: %s\n" : "FAIL line %d: %s: expected %lld was %lld: %s\n",
           line, s_test[s_now].name, expected, actual, message);
    longjmp(s_jump, 1);
}

static stream_t *stream_of(const h264e_t *enc)
{
    for (int i = s_streams - 1; i >= 0; i--) {
        if (s_stream[i].enc == enc) {
            return &s_stream[i];
        }
    }
    return NULL;
}

static void put_nal(FILE *f, const uint8_t *nal, size_t len)
{
    static const uint8_t start[4] = { 0, 0, 0, 1 };
    fwrite(start, 1, 4, f);
    fwrite(nal, 1, len, f);
}

static void close_stream(stream_t *s)
{
    if (s->h264 != NULL) {
        fclose(s->h264);
        fclose(s->yuv);
        s->h264 = s->yuv = NULL;
    }
    s->enc = NULL;
}

h264e_t *host_h264e_init(const h264e_config_t *cfg, void *memory, size_t memory_bytes)
{
    h264e_t *enc = h264e_init(cfg, memory, memory_bytes);
    if (enc == NULL || s_dir == NULL) {
        return enc;
    }
    /* A new encoder may lie where an old one did. */
    for (int i = 0; i < s_streams; i++) {
        if (s_stream[i].enc == enc) {
            close_stream(&s_stream[i]);
        }
    }
    if (s_streams == (int)(sizeof(s_stream) / sizeof(s_stream[0]))) {
        fprintf(stderr, "host: too many streams\n");
        exit(2);
    }
    stream_t *s = &s_stream[s_streams];
    char path[1024];
    memset(s, 0, sizeof(*s));
    s->enc = enc;
    s->test = s_now;
    s->width = cfg->width;
    s->height = cfg->height;
    s->coded_height = (cfg->height + 15) / 16 * 16;
    s->reference = cfg->reference;
    s->deblock = cfg->deblock && !cfg->reference;
    snprintf(s->file, sizeof(s->file), "t%02d_s%03d", s_now, s_streams);
    snprintf(path, sizeof(path), "%s/%s.h264", s_dir, s->file);
    s->h264 = fopen(path, "wb");
    snprintf(path, sizeof(path), "%s/%s.yuv", s_dir, s->file);
    s->yuv = fopen(path, "wb");
    size_t luma = (size_t)s->width * (size_t)s->coded_height;
    s->shadow[0] = calloc(luma + luma / 2, 1);
    if (s->h264 == NULL || s->yuv == NULL || s->shadow[0] == NULL) {
        fprintf(stderr, "host: cannot write to %s\n", s_dir);
        exit(2);
    }
    s->shadow[1] = s->shadow[0] + luma;
    s->shadow[2] = s->shadow[1] + luma / 4;
    uint8_t set[H264E_PARAM_MAX];
    put_nal(s->h264, set, h264e_sps(enc, set));
    put_nal(s->h264, set, h264e_pps(enc, set));
    s_streams++;
    return enc;
}

bool host_h264e_begin(h264e_t *enc, bool key, uint8_t *out, size_t cap)
{
    bool ok = h264e_begin(enc, key, out, cap);
    stream_t *s = stream_of(enc);
    if (ok && s != NULL) {
        s->out = out;
    }
    return ok;
}

size_t host_h264e_end(h264e_t *enc, h264e_picture_t *info)
{
    h264e_picture_t local;
    size_t len = h264e_end(enc, &local);
    stream_t *s = stream_of(enc);
    if (len == 0) {
        if (s != NULL) {
            s->lost++;
        }
        return 0;
    }
    if (info != NULL) {
        *info = local;
    }
    if (s_verbose) {
        printf("  picture: test %d stream %s %s bytes %zu qp %d intra %d inter %d skipped %d plain %d squeezed %d next_qp %d\n",
               s_now, s != NULL ? s->file : "-", local.key ? "key" : "p", len, local.qp, local.intra, local.inter,
               local.skipped, local.plain, local.squeezed, h264e_qp(enc));
    }
    if (s != NULL) {
        put_nal(s->h264, s->out, len);
        fwrite(s->shadow[0], 1, (size_t)s->width * (size_t)s->height, s->yuv);
        fwrite(s->shadow[1], 1, (size_t)(s->width / 2) * (size_t)(s->height / 2), s->yuv);
        fwrite(s->shadow[2], 1, (size_t)(s->width / 2) * (size_t)(s->height / 2), s->yuv);
        s->pictures++;
    }
    return len;
}

/* Called by h264e.c for every macroblock it sends, if it was built with -DH264E_PROBE=host_probe. */
void host_probe(const h264e_t *enc, int mb_x, int mb_y, const uint8_t *y, int y_stride, const uint8_t *cb,
                const uint8_t *cr, int c_stride);
void host_probe(const h264e_t *enc, int mb_x, int mb_y, const uint8_t *y, int y_stride, const uint8_t *cb,
                const uint8_t *cr, int c_stride)
{
    stream_t *s = stream_of(enc);
    if (s == NULL) {
        return;
    }
    for (int r = 0; r < 16; r++) {
        memcpy(s->shadow[0] + (size_t)(mb_y * 16 + r) * (size_t)s->width + (size_t)mb_x * 16, y + r * y_stride, 16);
    }
    for (int r = 0; r < 8; r++) {
        size_t at = (size_t)(mb_y * 8 + r) * (size_t)(s->width / 2) + (size_t)mb_x * 8;
        memcpy(s->shadow[1] + at, cb + r * c_stride, 8);
        memcpy(s->shadow[2] + at, cr + r * c_stride, 8);
    }
}

static int by_line(const void *a, const void *b)
{
    return ((const test_t *)a)->line - ((const test_t *)b)->line;
}

int main(int argc, char **argv)
{
    s_dir = argc > 1 ? argv[1] : NULL;
    s_verbose = getenv("HOST_VERBOSE") != NULL;
    qsort(s_test, (size_t)s_tests, sizeof(s_test[0]), by_line);
    for (s_now = 0; s_now < s_tests; s_now++) {
        if (s_verbose) {
            printf("RUN %d: %s\n", s_now, s_test[s_now].name);
        }
        if (setjmp(s_jump) == 0) {
            s_test[s_now].run();
            printf("PASS: %s\n", s_test[s_now].name);
        } else {
            s_failures++;
        }
    }
    if (s_dir != NULL) {
        char path[1024];
        snprintf(path, sizeof(path), "%s/manifest.txt", s_dir);
        FILE *f = fopen(path, "w");
        for (int i = 0; i < s_streams; i++) {
            stream_t *s = &s_stream[i];
            fprintf(f, "%s %d %d %d %d %d %d %d %s\n", s->file, s->width, s->height, s->pictures, s->lost, s->reference,
                    s->deblock, s->test, s_test[s->test].name);
            close_stream(s);
        }
        fclose(f);
    }
    printf("%d Tests %d Failures\n", s_tests, s_failures);
    return s_failures == 0 ? 0 : 1;
}

/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/* h264e_check: runs the encoder of components/h264e on a computer.
 *
 * tools/h264e_check.py builds this file, which takes h264e.c in as a part
 * of itself, and runs it; see there. It reads pictures as raw YUYV,
 * encodes them, and writes
 *
 *   - the stream as a raw .h264 file (each NAL unit after 00 00 00 01),
 *   - the pictures a decoder must show for it, as raw 4:2:0 (all luma,
 *     then Cb, then Cr), put together from what the encoder reports of
 *     every macroblock it sends (H264E_PROBE in h264e.c),
 *   - one line for each picture on the standard output, and one for
 *     every entry of a code table that was used (H264E_COVER).
 *
 * Usage: h264e_check IN.yuyv WIDTH HEIGHT OUT.h264 OUT.yuv [name=value ...]
 *   qp=26 qp_max=44 bytes=0 ref=1 threshold=0 deblock=0   h264e_config_t
 *   key=50      pictures from one key picture to the next
 *   cap=0       bytes of the buffer for a picture; 0: 4 times the samples
 *   noise=0     add this much noise to every sample, to make pictures no
 *               code can shorten (for the paths that are rarely taken)
 *
 * Usage: h264e_check tables
 *   checks that no code of a table is the beginning of another one of the
 *   same table, without which a decoder could not tell them apart.
 */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define H264E_PROBE h264e_check_probe
#define H264E_COVER h264e_check_cover
#include "../components/h264e/h264e.c"

static uint8_t *s_shadow[3];        /* what the decoder shows: luma, Cb, Cr */
static int s_width, s_coded_height;

void h264e_check_probe(const h264e_t *enc, int mb_x, int mb_y, const uint8_t *y, int y_stride, const uint8_t *cb,
                       const uint8_t *cr, int c_stride)
{
    (void)enc;
    for (int r = 0; r < 16; r++) {
        memcpy(s_shadow[0] + (size_t)(mb_y * 16 + r) * (size_t)s_width + (size_t)mb_x * 16, y + r * y_stride, 16);
    }
    for (int r = 0; r < 8; r++) {
        size_t at = (size_t)(mb_y * 8 + r) * (size_t)(s_width / 2) + (size_t)mb_x * 8;
        memcpy(s_shadow[1] + at, cb + r * c_stride, 8);
        memcpy(s_shadow[2] + at, cr + r * c_stride, 8);
    }
}

/* Which entries of the code tables were used: [table][a][b]. */
static uint8_t s_cover[11][48][17];

void h264e_check_cover(int table, int a, int b)
{
    s_cover[table][a][b] = 1;
}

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

/* One table of codes: none may be the beginning of another. Prints how
 * much of the code space it uses (1 means that no code is left over). */
static int check_codes(const char *name, int index, const uint8_t *len, const uint8_t *bits, int n)
{
    double space = 0;
    int bad = 0;
    for (int i = 0; i < n; i++) {
        if (len[i] == 0) {
            continue;
        }
        space += ldexp(1.0, -len[i]);
        for (int j = 0; j < n; j++) {
            if (j != i && len[j] >= len[i] && (bits[j] >> (len[j] - len[i])) == bits[i]) {
                printf("tables: %s %d: code %d is the beginning of code %d\n", name, index, i, j);
                bad++;
            }
        }
    }
    printf("tables: %s %d uses %.6f of the code space\n", name, index, space);
    return bad + (space > 1.0 ? 1 : 0);
}

static int check_tables(void)
{
    int bad = 0;
    for (int t = 0; t < 4; t++) {
        bad += check_codes("coeff_token", t, TOKEN_LEN[t], TOKEN_BITS[t], 68);
    }
    bad += check_codes("coeff_token_dc", 0, TOKEN_DC_LEN, TOKEN_DC_BITS, 20);
    for (int t = 0; t < 15; t++) {
        bad += check_codes("total_zeros", t + 1, ZEROS_LEN[t], ZEROS_BITS[t], 16);
    }
    for (int t = 0; t < 3; t++) {
        bad += check_codes("total_zeros_dc", t + 1, ZEROS_DC_LEN[t], ZEROS_DC_BITS[t], 4);
    }
    for (int t = 0; t < 7; t++) {
        bad += check_codes("run_before", t + 1, RUN_LEN[t], RUN_BITS[t], 15);
    }
    /* The table of coded_block_pattern must hold each value once. */
    for (int v = 0; v < 48; v++) {
        int found = 0;
        for (int i = 0; i < 48; i++) {
            found += CBP_INTER[i] == v;
        }
        if (found != 1) {
            printf("tables: coded_block_pattern %d is there %d times\n", v, found);
            bad++;
        }
    }
    printf("tables: %s\n", bad == 0 ? "ok" : "FAILED");
    return bad == 0 ? 0 : 1;
}

static void put_nal(FILE *f, const uint8_t *nal, size_t len)
{
    static const uint8_t start[4] = { 0, 0, 0, 1 };
    fwrite(start, 1, 4, f);
    fwrite(nal, 1, len, f);
}

int main(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "tables") == 0) {
        return check_tables();
    }
    if (argc < 6) {
        fprintf(stderr, "usage: h264e_check IN.yuyv WIDTH HEIGHT OUT.h264 OUT.yuv [name=value ...]\n");
        return 2;
    }
    int width = atoi(argv[2]), height = atoi(argv[3]);
    h264e_config_t cfg = {
        .width = (uint16_t)width,
        .height = (uint16_t)height,
        .qp = (uint8_t)option(argc, argv, "qp", 26),
        .qp_max = (uint8_t)option(argc, argv, "qp_max", 0),
        .picture_bytes = (uint32_t)option(argc, argv, "bytes", 0),
        .reference = option(argc, argv, "ref", 1) != 0,
        .threshold = (uint8_t)option(argc, argv, "threshold", 0),
        .deblock = option(argc, argv, "deblock", 0) != 0,
    };
    long key_every = option(argc, argv, "key", 50), noise = option(argc, argv, "noise", 0);
    size_t cap = (size_t)option(argc, argv, "cap", 0);
    if (cap == 0) {
        cap = (size_t)width * (size_t)height * 4;
    }

    size_t memory_bytes = H264E_BYTES(width, height, cfg.reference);
    /* One byte off an even address, and a guard after the end: the encoder
     * must cope with the first and leave the second alone. */
    uint8_t *memory = malloc(memory_bytes + 1 + 64);
    uint8_t *picture = malloc(cap + 64);
    FILE *in = fopen(argv[1], "rb"), *out = fopen(argv[4], "wb"), *rec = fopen(argv[5], "wb");
    if (memory == NULL || picture == NULL || in == NULL || out == NULL || rec == NULL) {
        fprintf(stderr, "h264e_check: cannot open the files or get memory\n");
        return 2;
    }
    memset(memory + 1 + memory_bytes, 0xA5, 64);
    h264e_t *enc = h264e_init(&cfg, memory + 1, memory_bytes);
    if (enc == NULL) {
        fprintf(stderr, "h264e_check: h264e_init refused the settings\n");
        return 2;
    }

    s_width = width;
    s_coded_height = (height + 15) / 16 * 16;
    size_t luma = (size_t)width * (size_t)s_coded_height;
    s_shadow[0] = calloc(luma + luma / 2, 1);
    s_shadow[1] = s_shadow[0] + luma;
    s_shadow[2] = s_shadow[1] + luma / 4;

    uint8_t sps[H264E_PARAM_MAX], pps[H264E_PARAM_MAX];
    size_t sps_len = h264e_sps(enc, sps), pps_len = h264e_pps(enc, pps);
    size_t frame_bytes = (size_t)width * (size_t)height * 2;
    uint8_t *frame = malloc(frame_bytes);
    uint32_t seed = 12345;
    long total = 0;
    double error = 0, samples = 0;

    for (long n = 0; fread(frame, 1, frame_bytes, in) == frame_bytes; n++) {
        for (size_t i = 0; noise > 0 && i < frame_bytes; i++) {
            seed = seed * 1664525u + 1013904223u;
            int v = frame[i] + (int)((seed >> 16) % (uint32_t)(2 * noise + 1)) - (int)noise;
            frame[i] = (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
        }
        memset(picture + cap, 0x5A, 64);
        if (!h264e_begin(enc, n % key_every == 0, picture, cap)) {
            fprintf(stderr, "h264e_check: h264e_begin failed at picture %ld\n", n);
            return 1;
        }
        for (int y = 0; y < height; y += 16) {
            if (!h264e_rows(enc, frame + (size_t)y * (size_t)width * 2, height - y < 16 ? height - y : 16)) {
                fprintf(stderr, "h264e_check: h264e_rows failed at picture %ld, line %d\n", n, y);
                return 1;
            }
        }
        h264e_picture_t info;
        size_t len = h264e_end(enc, &info);
        if (len == 0 || len > cap) {
            fprintf(stderr, "h264e_check: h264e_end gave %zu bytes at picture %ld\n", len, n);
            return 1;
        }
        for (int i = 0; i < 64; i++) {
            if (picture[cap + (size_t)i] != 0x5A || memory[1 + memory_bytes + (size_t)i] != 0xA5) {
                fprintf(stderr, "h264e_check: bytes after a buffer were written at picture %ld\n", n);
                return 1;
            }
        }
        if (info.key) {
            put_nal(out, sps, sps_len);
            put_nal(out, pps, pps_len);
        }
        put_nal(out, picture, len);
        /* The decoder shows the picture without the lines added at the bottom. */
        fwrite(s_shadow[0], 1, (size_t)width * (size_t)height, rec);
        fwrite(s_shadow[1], 1, (size_t)(width / 2) * (size_t)(height / 2), rec);
        fwrite(s_shadow[2], 1, (size_t)(width / 2) * (size_t)(height / 2), rec);
        total += (long)len;
        for (int y = 0; y < height; y++) {
            for (int x = 0; x < width; x++) {
                int d = frame[((size_t)y * (size_t)width + (size_t)x) * 2] - s_shadow[0][(size_t)y * (size_t)width + (size_t)x];
                error += d * d;
            }
        }
        samples += (double)width * height;
        printf("picture %ld %s bytes %zu qp %d intra %d inter %d skipped %d plain %d squeezed %d next_qp %d\n", n,
               info.key ? "key" : "p", len, info.qp, info.intra, info.inter, info.skipped, info.plain, info.squeezed,
               h264e_qp(enc));
    }
    printf("total %ld\n", total);
    /* How close the pictures are to their sources, in brightness: 10 * log10(255^2 / mean squared error). */
    printf("psnr %.2f\n", error == 0 ? 99.0 : 10.0 * log10(65025.0 * samples / error));
    for (int t = 0; t < 11; t++) {
        for (int a = 0; a < 48; a++) {
            for (int b = 0; b < 17; b++) {
                if (s_cover[t][a][b] != 0) {
                    printf("cover %d %d %d\n", t, a, b);
                }
            }
        }
    }
    fclose(out);
    fclose(rec);
    return 0;
}

/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/* On-device tests for components/h264e. They need no camera: the pictures
 * are made here with whole numbers only, so this file makes the same
 * pictures on every processor and with every compiler.
 *
 * The encoder's logic was checked on a computer against ffmpeg's decoder
 * (tools/h264e_check.py). What these tests add on the board: the build
 * for the ESP32 refuses what the header says it refuses, stays inside its
 * two buffers, and writes the very bytes the build on the computer wrote.
 * For the last, the "golden" tests compare a checksum of everything the
 * encoder writes with values taken on a computer from streams that ffmpeg
 * decoded (see GOLDEN below). */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "h264e.h"
#include "unity.h"

#define GUARD           16          /* bytes on each side of a buffer that must stay as they are */
#define GUARD_BYTE      0xA5
#define MAX_W           96          /* the largest picture that is encoded in the static memory */
#define MAX_H           80
#define MEMORY_BYTES    H264E_BYTES(MAX_W, MAX_H, true)
#define OUT_BYTES       6144        /* the largest buffer for a picture */
#define PICTURES        8           /* pictures of a golden stream */

static uint8_t s_memory[GUARD + 3 + MEMORY_BYTES + GUARD];
static uint8_t s_out[GUARD + OUT_BYTES + GUARD];
static uint8_t s_strip[160 * 2 * 16];       /* 16 lines of the widest picture, as YUYV */
static char s_msg[256];

/* Fail with a message made as printf makes it, unless `ok` holds. */
#define CHECK(ok, ...) \
    do { \
        if (!(ok)) { \
            snprintf(s_msg, sizeof(s_msg), __VA_ARGS__); \
            TEST_FAIL_MESSAGE(s_msg); \
        } \
    } while (0)

/* ---- Pictures ------------------------------------------------------------ */

/* Which picture to make. */
typedef struct {
    uint16_t width, height;
    uint16_t n;         /* its number in the scene: the square moves with it, the noise changes */
    uint8_t noise;      /* every byte is off by up to this much, either way */
    bool flat;          /* no scene: one grey everywhere */
    bool touched;       /* 8 x 8 samples in the macroblock at (2, 1) are 24 brighter */
} shot_t;

static uint8_t clip255(int v)
{
    return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
}

/* The next value of the noise, -amount to amount, from a generator that
 * works in 32 bits without a sign and so gives the same on every machine. */
static int next_noise(uint32_t *seed, int amount)
{
    *seed = *seed * 1664525u + 1013904223u;
    return (int)((*seed >> 16) % (uint32_t)(2 * amount + 1)) - amount;
}

/* One place of the picture without its noise: brightness and the two colours. */
static void place(const shot_t *s, int x, int y, int *luma, int *u, int *v)
{
    const int sx = 4 + 5 * s->n, sy = 4 + 3 * s->n;
    if (s->flat) {
        *luma = 120;
        *u = *v = 128;
    } else if (x >= sx && x < sx + 16 && y >= sy && y < sy + 16) {
        /* A square with a pattern, which moves 5 to the right and 3 down with every picture. */
        *luma = 180 + 2 * (x - sx) - (y - sy) + (((x ^ y) & 2) != 0 ? 16 : 0);
        *u = 84;
        *v = 196;
    } else if (s->n >= 3 && x >= 32 && x < 64 && y >= 16 && y < 32) {
        /* A bright bar of two macroblocks, which is there from picture 3 on. */
        *luma = 228;
        *u = *v = 128;
    } else {
        /* A slope, and below line 32 stripes with a pattern in them. */
        *luma = 32 + x + y / 2 + (y >= 32 && (x & 8) != 0 ? ((x * 5 + y * 3) & 7) * 6 : 0);
        *u = 112 + x / 4;
        *v = 152 - y / 4;
    }
    if (s->touched && x >= 40 && x < 48 && y >= 20 && y < 28) {
        *luma += 24;
    }
}

/* `lines` lines of the picture from line `top` on, as YUYV. */
static void make_lines(uint8_t *yuyv, const shot_t *s, int top, int lines)
{
    for (int y = top; y < top + lines; y++) {
        uint32_t seed = ((uint32_t)s->n * 0x9E3779B1u) ^ ((uint32_t)y * 0x85EBCA6Bu) ^ 0x2545F491u;
        for (int x = 0; x < s->width; x += 2) {
            int luma0, luma1, u, v, unused_u, unused_v;
            place(s, x, y, &luma0, &u, &v);
            place(s, x + 1, y, &luma1, &unused_u, &unused_v);
            *yuyv++ = clip255(luma0 + next_noise(&seed, s->noise));
            *yuyv++ = clip255(u + next_noise(&seed, s->noise));
            *yuyv++ = clip255(luma1 + next_noise(&seed, s->noise));
            *yuyv++ = clip255(v + next_noise(&seed, s->noise));
        }
    }
}

/* Encode one picture into `out`. Returns its length, or 0 if a call failed. */
static size_t encode(h264e_t *enc, const shot_t *s, bool key, uint8_t *out, size_t cap, h264e_picture_t *info)
{
    if (!h264e_begin(enc, key, out, cap)) {
        return 0;
    }
    for (int y = 0; y < s->height; y += 16) {
        int lines = s->height - y < 16 ? s->height - y : 16;
        make_lines(s_strip, s, y, lines);
        if (!h264e_rows(enc, s_strip, lines)) {
            h264e_end(enc, NULL);
            return 0;
        }
    }
    return h264e_end(enc, info);
}

/* ---- Checksums and guards ------------------------------------------------ */

#define FNV_START 2166136261u

/* FNV-1a, carried on from `hash`. */
static uint32_t fnv(uint32_t hash, const uint8_t *data, size_t bytes)
{
    for (size_t i = 0; i < bytes; i++) {
        hash = (hash ^ data[i]) * 16777619u;
    }
    return hash;
}

/* A length and then that many bytes. The length goes in as 4 bytes, lowest first. */
static uint32_t fnv_unit(uint32_t hash, const uint8_t *data, size_t bytes)
{
    const uint8_t length[4] = { (uint8_t)bytes, (uint8_t)(bytes >> 8), (uint8_t)(bytes >> 16), (uint8_t)(bytes >> 24) };
    return fnv(fnv(hash, length, 4), data, bytes);
}

/* A block of memory of which one part is handed out. The rest must stay as it is. */
typedef struct {
    uint8_t *block;
    size_t bytes;
    size_t start, len;      /* the part handed out */
} guarded_t;

/* Fill the block with guard bytes and the part to hand out with `fill`. Returns that part. */
static uint8_t *guard(guarded_t *g, uint8_t *block, size_t bytes, size_t start, size_t len, uint8_t fill)
{
    g->block = block;
    g->bytes = bytes;
    g->start = start;
    g->len = len;
    memset(block, GUARD_BYTE, bytes);
    memset(block + start, fill, len);
    return block + start;
}

/* True if no byte outside the part handed out was changed. */
static bool guard_whole(const guarded_t *g)
{
    for (size_t i = 0; i < g->bytes; i++) {
        if ((i < g->start || i >= g->start + g->len) && g->block[i] != GUARD_BYTE) {
            return false;
        }
    }
    return true;
}

/* How far into the block the encoder's memory starts: at an odd address,
 * which an encoder that needs its state at a multiple of 4 must cope with. */
static size_t odd_start(const uint8_t *block)
{
    return GUARD + (((uintptr_t)(block + GUARD) & 1u) != 0 ? 0u : 1u);
}

/* ---- Refusals ------------------------------------------------------------ */

TEST_CASE("h264e: settings that cannot work are refused, the limits themselves are taken", "[h264e]")
{
    static const struct {
        const char *what;
        h264e_config_t cfg;
        bool taken;
    } SET[] = {
        { .what = "64 x 48 at qp 26", .cfg = { .width = 64, .height = 48, .qp = 26, .reference = true }, .taken = true },
        { .what = "a width of 72", .cfg = { .width = 72, .height = 48, .qp = 26, .reference = true }, .taken = false },
        { .what = "a width of 8", .cfg = { .width = 8, .height = 48, .qp = 26 }, .taken = false },
        { .what = "a height of 47", .cfg = { .width = 64, .height = 47, .qp = 26, .reference = true }, .taken = false },
        { .what = "a height of 40", .cfg = { .width = 64, .height = 40, .qp = 26, .reference = true }, .taken = true },
        { .what = "qp 9", .cfg = { .width = 64, .height = 48, .qp = 9 }, .taken = false },
        { .what = "qp 10", .cfg = { .width = 64, .height = 48, .qp = 10 }, .taken = true },
        { .what = "qp 51", .cfg = { .width = 64, .height = 48, .qp = 51 }, .taken = true },
        { .what = "qp 52", .cfg = { .width = 64, .height = 48, .qp = 52 }, .taken = false },
        { .what = "qp 30 with qp_max 29", .cfg = { .width = 64, .height = 48, .qp = 30, .qp_max = 29 }, .taken = false },
        { .what = "qp 30 with qp_max 30", .cfg = { .width = 64, .height = 48, .qp = 30, .qp_max = 30 }, .taken = true },
        { .what = "qp_max 52", .cfg = { .width = 64, .height = 48, .qp = 30, .qp_max = 52 }, .taken = false },
    };
    for (size_t i = 0; i < sizeof(SET) / sizeof(SET[0]); i++) {
        /* More memory than any of them needs: it is the setting that is refused. */
        h264e_t *enc = h264e_init(&SET[i].cfg, s_memory, sizeof(s_memory));
        CHECK((enc != NULL) == SET[i].taken, "%s was %s", SET[i].what, enc != NULL ? "taken" : "refused");
    }

    /* Memory: one byte short is refused, the size the header names is enough. */
    for (int reference = 0; reference < 2; reference++) {
        const h264e_config_t cfg = { .width = 96, .height = 72, .qp = 26, .reference = reference != 0 };
        const size_t need = H264E_BYTES(96, 72, reference != 0);
        CHECK(h264e_init(&cfg, s_memory, need - 1) == NULL, "reference %d: %u bytes were taken, one short of H264E_BYTES",
              reference, (unsigned)(need - 1));
        CHECK(h264e_init(&cfg, s_memory, need) != NULL, "reference %d: H264E_BYTES = %u bytes were refused", reference,
              (unsigned)need);
    }

    /* qp 0 stands for 26. */
    const h264e_config_t usual = { .width = 64, .height = 48 };
    h264e_t *enc = h264e_init(&usual, s_memory, sizeof(s_memory));
    TEST_ASSERT_NOT_NULL_MESSAGE(enc, "qp 0 was refused");
    TEST_ASSERT_EQUAL_INT_MESSAGE(26, h264e_qp(enc), "qp 0 is not 26");
}

TEST_CASE("h264e: calls out of order and wrong numbers of lines are refused and do no harm", "[h264e]")
{
    /* 64 x 40: two rows of 16 lines and one of 8. */
    const h264e_config_t cfg = { .width = 64, .height = 40, .qp = 26, .reference = true };
    const size_t cap = 4096;
    uint8_t *const out = s_out + GUARD;
    uint32_t clean[2] = { 0, 0 };
    h264e_picture_t info;

    /* Two pictures the plain way, to compare with. */
    h264e_t *enc = h264e_init(&cfg, s_memory, sizeof(s_memory));
    TEST_ASSERT_NOT_NULL_MESSAGE(enc, "h264e_init refused 64 x 40");
    for (int n = 0; n < 2; n++) {
        const shot_t shot = { .width = 64, .height = 40, .n = (uint16_t)n, .noise = 1 };
        size_t len = encode(enc, &shot, false, out, cap, &info);
        CHECK(len > 0, "picture %d the plain way failed", n);
        clean[n] = fnv_unit(FNV_START, out, len);
    }

    /* The same two pictures with every wrong call tried on the way. */
    enc = h264e_init(&cfg, s_memory, sizeof(s_memory));
    TEST_ASSERT_NOT_NULL_MESSAGE(enc, "h264e_init refused 64 x 40 the second time");
    TEST_ASSERT_FALSE_MESSAGE(h264e_rows(enc, s_strip, 16), "h264e_rows took lines before h264e_begin");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, h264e_end(enc, &info), "h264e_end gave a picture before h264e_begin");
    TEST_ASSERT_FALSE_MESSAGE(h264e_begin(enc, false, out, H264E_PICTURE_MIN(64, 40) - 1),
                              "h264e_begin took a buffer one byte under H264E_PICTURE_MIN");
    for (int n = 0; n < 2; n++) {
        const shot_t shot = { .width = 64, .height = 40, .n = (uint16_t)n, .noise = 1 };
        TEST_ASSERT_TRUE_MESSAGE(h264e_begin(enc, false, out, cap), "h264e_begin failed");
        TEST_ASSERT_FALSE_MESSAGE(h264e_begin(enc, true, out, cap), "h264e_begin started a picture inside a picture");

        make_lines(s_strip, &shot, 0, 16);
        TEST_ASSERT_FALSE_MESSAGE(h264e_rows(enc, s_strip, 8), "8 lines were taken where 16 are due");
        TEST_ASSERT_FALSE_MESSAGE(h264e_rows(enc, s_strip, 0), "0 lines were taken");
        TEST_ASSERT_FALSE_MESSAGE(h264e_rows(enc, s_strip, 17), "17 lines were taken");
        TEST_ASSERT_TRUE_MESSAGE(h264e_rows(enc, s_strip, 16), "the first 16 lines were refused");
        make_lines(s_strip, &shot, 16, 16);
        TEST_ASSERT_TRUE_MESSAGE(h264e_rows(enc, s_strip, 16), "the second 16 lines were refused");
        make_lines(s_strip, &shot, 32, 8);
        TEST_ASSERT_FALSE_MESSAGE(h264e_rows(enc, s_strip, 16), "16 lines were taken where 8 are left");
        TEST_ASSERT_TRUE_MESSAGE(h264e_rows(enc, s_strip, 8), "the last 8 lines were refused");
        TEST_ASSERT_FALSE_MESSAGE(h264e_rows(enc, s_strip, 8), "8 lines were taken after the last row");
        TEST_ASSERT_FALSE_MESSAGE(h264e_rows(enc, s_strip, 16), "16 lines were taken after the last row");

        size_t len = h264e_end(enc, &info);
        CHECK(len > 0, "picture %d: h264e_end gave nothing", n);
        uint32_t hash = fnv_unit(FNV_START, out, len);
        CHECK(hash == clean[n], "picture %d: the refused calls changed it: 0x%08lX, the plain way 0x%08lX", n,
              (unsigned long)hash, (unsigned long)clean[n]);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(0, h264e_end(enc, &info), "h264e_end gave the same picture twice");
    }
}

TEST_CASE("h264e: a picture with lines missing is lost, and the next one is a key picture", "[h264e]")
{
    uint8_t *const out = s_out + GUARD;
    for (int reference = 0; reference < 2; reference++) {
        const h264e_config_t cfg = { .width = 64, .height = 40, .qp = 26, .reference = reference != 0, .threshold = 2 };
        h264e_t *enc = h264e_init(&cfg, s_memory, sizeof(s_memory));
        TEST_ASSERT_NOT_NULL_MESSAGE(enc, "h264e_init refused 64 x 40");
        /* Pictures 2 and 5 lose their lines: one after its first row, one before any. No picture asks for a key. */
        for (int n = 0; n < 8; n++) {
            const shot_t shot = { .width = 64, .height = 40, .n = (uint16_t)n, .noise = 1 };
            h264e_picture_t info = { .key = false };
            if (n == 2 || n == 5) {
                TEST_ASSERT_TRUE_MESSAGE(h264e_begin(enc, false, out, OUT_BYTES), "h264e_begin failed");
                if (n == 2) {
                    make_lines(s_strip, &shot, 0, 16);
                    TEST_ASSERT_TRUE_MESSAGE(h264e_rows(enc, s_strip, 16), "h264e_rows failed");
                }
                CHECK(h264e_end(enc, &info) == 0, "reference %d, picture %d: h264e_end gave a picture with lines missing",
                      reference, n);
                continue;
            }
            size_t len = encode(enc, &shot, false, out, OUT_BYTES, &info);
            bool want_key = n == 0 || n == 3 || n == 6;
            CHECK(len > 0, "reference %d, picture %d failed", reference, n);
            CHECK(info.key == want_key && out[0] == (want_key ? 0x65 : 0x41),
                  "reference %d, picture %d: key %d, first byte 0x%02X, but %s picture is due", reference, n, info.key,
                  out[0], want_key ? "a key" : "another");
            CHECK(!want_key || (info.skipped == 0 && info.inter == 0 && info.intra == 12),
                  "reference %d, picture %d: a key picture with %d intra, %d inter, %d skipped of 12", reference, n,
                  info.intra, info.inter, info.skipped);
        }
    }
}

/* ---- Bounds -------------------------------------------------------------- */

TEST_CASE("h264e: two key pictures in a row never have the same number, also around a lost one", "[h264e]")
{
    uint8_t *const out = s_out + GUARD;
    const h264e_config_t cfg = { .width = 64, .height = 40, .qp = 26, .reference = true };
    h264e_t *enc = h264e_init(&cfg, s_memory, sizeof(s_memory));
    TEST_ASSERT_NOT_NULL_MESSAGE(enc, "h264e_init refused 64 x 40");
    /* Every picture is a key picture; pictures 2, 5 and 6 are begun and lost. A key picture
     * starts with 65 B8, then the last bit of frame_num (0) and idr_pic_id, which is 1 (bits
     * 010) or 2 (bits 011). */
    int last = 0;
    for (int n = 0; n < 10; n++) {
        const shot_t shot = { .width = 64, .height = 40, .n = (uint16_t)n, .noise = 1 };
        h264e_picture_t info = { .key = false };
        if (n == 2 || n == 5 || n == 6) {
            TEST_ASSERT_TRUE_MESSAGE(h264e_begin(enc, true, out, OUT_BYTES), "h264e_begin failed");
            CHECK(h264e_end(enc, &info) == 0, "picture %d: h264e_end gave a picture without lines", n);
            continue;
        }
        size_t len = encode(enc, &shot, true, out, OUT_BYTES, &info);
        CHECK(len > 3 && info.key && out[0] == 0x65 && out[1] == 0xB8, "picture %d is no key picture: %02X %02X", n,
              out[0], out[1]);
        int id = (out[2] & 0xF0) == 0x20 ? 1 : (out[2] & 0xF0) == 0x30 ? 2 : 0;
        CHECK(id != 0 && id != last, "picture %d has idr_pic_id %d after %d (third byte 0x%02X)", n, id, last, out[2]);
        last = id;
    }
}

TEST_CASE("h264e: nothing is written outside the two buffers, wherever the memory starts", "[h264e]")
{
    static const uint8_t FILL[4] = { 0x00, 0xFF, 0x5A, GUARD_BYTE };
    for (int reference = 0; reference < 2; reference++) {
        const h264e_config_t cfg = { .width = 96, .height = 72, .qp = 20, .reference = reference != 0 };
        const size_t need = H264E_BYTES(96, 72, reference != 0);
        /* The smallest buffer for a picture, which squeezes it, and a large one. */
        for (int small = 0; small < 2; small++) {
            const size_t cap = small != 0 ? H264E_PICTURE_MIN(96, 72) : OUT_BYTES;
            uint32_t first = 0;
            /* The memory at each of four addresses in a row, and with other bytes in it each time. */
            for (size_t skew = 0; skew < 4; skew++) {
                guarded_t gm, go;
                uint8_t *memory = guard(&gm, s_memory, sizeof(s_memory), GUARD + skew, need, FILL[skew]);
                uint8_t *out = guard(&go, s_out, sizeof(s_out), GUARD, cap, FILL[skew]);
                h264e_t *enc = h264e_init(&cfg, memory, need);
                CHECK(enc != NULL, "reference %d, memory at +%u: h264e_init refused H264E_BYTES", reference, (unsigned)skew);
                uint32_t hash = FNV_START;
                unsigned squeezed = 0;
                for (int n = 0; n < 3; n++) {
                    const shot_t shot = { .width = 96, .height = 72, .n = (uint16_t)n, .noise = 2 };
                    h264e_picture_t info;
                    size_t len = encode(enc, &shot, false, out, cap, &info);
                    CHECK(len > 0 && len <= cap, "reference %d, buffer %u, memory at +%u, picture %d: %u bytes", reference,
                          (unsigned)cap, (unsigned)skew, n, (unsigned)len);
                    CHECK(guard_whole(&gm), "reference %d, buffer %u, memory at +%u, picture %d: written outside the memory",
                          reference, (unsigned)cap, (unsigned)skew, n);
                    CHECK(guard_whole(&go), "reference %d, buffer %u, memory at +%u, picture %d: written outside the buffer",
                          reference, (unsigned)cap, (unsigned)skew, n);
                    hash = fnv_unit(hash, out, len);
                    squeezed += info.squeezed;
                }
                CHECK((squeezed > 0) == (small != 0), "reference %d, buffer %u: %u macroblocks squeezed", reference,
                      (unsigned)cap, squeezed);
                if (skew == 0) {
                    first = hash;
                }
                CHECK(hash == first, "reference %d, buffer %u: memory at +%u gives 0x%08lX, at +0 0x%08lX", reference,
                      (unsigned)cap, (unsigned)skew, (unsigned long)hash, (unsigned long)first);
            }
        }
    }
}

/* ---- Golden streams ------------------------------------------------------ */

/* The set-ups. Each encodes pictures 0 to 7 of the scene. */
typedef struct {
    h264e_config_t cfg;
    uint16_t cap;           /* bytes of the buffer for a picture */
    uint8_t key_every;      /* a key picture is asked for every so many pictures */
    uint8_t noise;          /* of the scene */
} stream_t;

enum { STREAM_A, STREAM_B, STREAM_C, STREAM_D, STREAM_E, STREAM_F, STREAM_G, STREAMS };

static const stream_t STREAM[STREAMS] = {
    [STREAM_A] = { .cfg = { .width = 96, .height = 80, .qp = 26, .reference = true },
                   .cap = OUT_BYTES, .key_every = 5, .noise = 1 },
    [STREAM_B] = { .cfg = { .width = 96, .height = 72, .qp = 30, .reference = false, .threshold = 2 },
                   .cap = OUT_BYTES, .key_every = 8, .noise = 1 },
    [STREAM_C] = { .cfg = { .width = 64, .height = 48, .qp = 28, .reference = false, .deblock = true },
                   .cap = OUT_BYTES, .key_every = 6, .noise = 0 },
    [STREAM_D] = { .cfg = { .width = 96, .height = 80, .qp = 22, .qp_max = 40, .picture_bytes = 300, .reference = true },
                   .cap = OUT_BYTES, .key_every = 8, .noise = 3 },
    [STREAM_E] = { .cfg = { .width = 96, .height = 72, .qp = 20, .reference = true },
                   .cap = 300, .key_every = 4, .noise = 2 },
    [STREAM_F] = { .cfg = { .width = 64, .height = 48, .qp = 10, .reference = true },
                   .cap = OUT_BYTES, .key_every = 4, .noise = 120 },
    [STREAM_G] = { .cfg = { .width = 160, .height = 120, .qp = 26, .reference = true },
                   .cap = 8192, .key_every = 8, .noise = 1 },
};

/*
 * The checksum of each golden stream after each of its pictures: FNV-1a
 * over the length and the bytes of the two parameter sets, then over the
 * length and the bytes of every picture so far (fnv_unit() above).
 *
 * Where these values come from (December 2026). This file was built on a
 * computer with h264e.c and a stand-in for unity.h, four ways: plain
 * `char` signed and unsigned, with and without the compiler's checks for
 * wrong memory use and undefined behaviour. All four wrote the same
 * streams. Every stream the tests of this file make was written to a file
 * as raw .h264 and decoded by ffmpeg, which had no complaint about any of
 * them and, for all but stream C (whose pictures the decoder's loop
 * filter changes), showed byte for byte the pictures the encoder says a
 * decoder will show (H264E_PROBE in h264e.c). So a board that gives
 * these values writes streams that a decoder accepts.
 *
 * How to renew them after the encoder's output has changed:
 *
 *  1. `python3 tools/h264e_check.py` must pass. A value from an encoder
 *     that fails there proves nothing.
 *  2. Run these tests on a computer: `python3 tools/h264e_golden/golden.py`
 *     builds this file and h264e.c with the computer's C compiler and a
 *     stand-in for Unity. Each golden test whose stream changed fails
 *     with "computed { ... }", which is the new line for this table.
 *  3. The same script has ffmpeg decode the streams of that run, as
 *     described above: take the new lines only if it says so. If a test fails before it comes to
 *     compare (for example because nothing is squeezed any more), its
 *     set-up in STREAM needs another look first.
 *
 * A failing run on the board prints the same "computed { ... }", but do
 * not take values from there: the board is what these tests check.
 */
static const uint32_t GOLDEN[STREAMS][PICTURES] = {
    [STREAM_A] = { 0x9A5CF670, 0x22C6175A, 0x29310BEC, 0xCE8D6573, 0x8ACBD88E, 0x22C5926B, 0x2858FE9B, 0x87096E4A },
    [STREAM_B] = { 0x8B04B27C, 0x94A23306, 0xDC0FC88A, 0x0E9C6ACE, 0x3FF088FC, 0x797A395C, 0x4016F466, 0xF9F68FC8 },
    [STREAM_C] = { 0x6E6B5335, 0x5901792B, 0x6B5E20EB, 0x5DE72BB6, 0xE3789B3E, 0x87321758, 0x74CE1D80, 0x65CDA48E },
    [STREAM_D] = { 0x83FEBFAA, 0x47A25035, 0x0AAC8E92, 0x7E1A30E7, 0xEFE71E79, 0x6164BB1E, 0x22BCCEC3, 0xB26A8647 },
    [STREAM_E] = { 0xFADA25AB, 0x7FC992C1, 0x31392772, 0xADD6B516, 0xABC17F62, 0x901C7DEC, 0x042CE4DB, 0xE3DBD9E9 },
    [STREAM_F] = { 0x78046921, 0x11E8F1C6, 0xB1797C3D, 0x244ABC44, 0x3D267056, 0x3032935B, 0x119472B3, 0xF66065CB },
    [STREAM_G] = { 0x9505F540, 0x056398C5, 0xE7472728, 0x93A178F0, 0x25C32281, 0xC181F046, 0x6814648D, 0x3A097A41 },
};

/* What the last golden stream gave, picture by picture, and the counts
 * of its key pictures and of its other pictures added up. */
enum { OF_KEY, OF_OTHERS };

static uint32_t s_hash[PICTURES];
static size_t s_len[PICTURES];
static h264e_picture_t s_info[PICTURES];
static h264e_picture_t s_sum[2];

/*
 * Encode golden stream `which`. Both blocks get guard bytes around the
 * part the encoder is given, and the encoder's memory starts at an odd
 * address. Returns false, with the reason in s_msg, if a call failed or
 * a byte outside the two buffers was written.
 */
static bool golden_run(int which, uint8_t *memory_block, size_t memory_bytes, uint8_t *out_block, size_t out_bytes)
{
    const stream_t *s = &STREAM[which];
    const size_t need = H264E_BYTES(s->cfg.width, s->cfg.height, s->cfg.reference);
    const char name = (char)('A' + which);
    guarded_t gm, go;
    uint8_t sps[H264E_PARAM_MAX], pps[H264E_PARAM_MAX];

    if (memory_bytes < GUARD + 1 + need + GUARD || out_bytes < GUARD + (size_t)s->cap + GUARD) {
        snprintf(s_msg, sizeof(s_msg), "stream %c: the test's own buffers are too small", name);
        return false;
    }
    uint8_t *memory = guard(&gm, memory_block, memory_bytes, odd_start(memory_block), need, 0);
    uint8_t *out = guard(&go, out_block, out_bytes, GUARD, s->cap, 0);
    h264e_t *enc = h264e_init(&s->cfg, memory, need);
    memset(s_sum, 0, sizeof(s_sum));
    if (enc == NULL) {
        snprintf(s_msg, sizeof(s_msg), "stream %c: h264e_init refused it", name);
        return false;
    }
    uint32_t hash = FNV_START;
    hash = fnv_unit(hash, sps, h264e_sps(enc, sps));
    hash = fnv_unit(hash, pps, h264e_pps(enc, pps));
    for (int n = 0; n < PICTURES; n++) {
        const shot_t shot = { .width = s->cfg.width, .height = s->cfg.height, .n = (uint16_t)n, .noise = s->noise };
        size_t len = encode(enc, &shot, n % s->key_every == 0, out, s->cap, &s_info[n]);
        if (len == 0 || len > s->cap) {
            snprintf(s_msg, sizeof(s_msg), "stream %c, picture %d: %u bytes for a buffer of %u", name, n, (unsigned)len,
                     (unsigned)s->cap);
            return false;
        }
        if (!guard_whole(&gm) || !guard_whole(&go)) {
            snprintf(s_msg, sizeof(s_msg), "stream %c, picture %d: bytes outside %s were written", name, n,
                     guard_whole(&gm) ? "the picture's buffer" : "the encoder's memory");
            return false;
        }
        hash = fnv_unit(hash, out, len);
        s_hash[n] = hash;
        s_len[n] = len;
        h264e_picture_t *sum = &s_sum[s_info[n].key ? OF_KEY : OF_OTHERS];
        sum->intra = (uint16_t)(sum->intra + s_info[n].intra);
        sum->inter = (uint16_t)(sum->inter + s_info[n].inter);
        sum->skipped = (uint16_t)(sum->skipped + s_info[n].skipped);
        sum->plain = (uint16_t)(sum->plain + s_info[n].plain);
        sum->squeezed = (uint16_t)(sum->squeezed + s_info[n].squeezed);
    }
    return true;
}

/* Compare what golden_run() gave with the table. */
static void golden_compare(int which)
{
    int first = -1;
    for (int n = PICTURES - 1; n >= 0; n--) {
        if (s_hash[n] != GOLDEN[which][n]) {
            first = n;
        }
    }
    if (first >= 0) {
        size_t at = (size_t)snprintf(s_msg, sizeof(s_msg), "stream %c differs from picture %d on; computed {", 'A' + which,
                                     first);
        for (int n = 0; n < PICTURES && at < sizeof(s_msg); n++) {
            at += (size_t)snprintf(s_msg + at, sizeof(s_msg) - at, " 0x%08lX%s", (unsigned long)s_hash[n],
                                   n < PICTURES - 1 ? "," : " }");
        }
        TEST_FAIL_MESSAGE(s_msg);
    }
}

/* Golden stream `which` in the static memory. */
static void golden(int which)
{
    TEST_ASSERT_TRUE_MESSAGE(golden_run(which, s_memory, sizeof(s_memory), s_out, sizeof(s_out)), s_msg);
}

TEST_CASE("h264e: golden stream A: the last picture kept, qp 26, a key picture every 5", "[h264e]")
{
    golden(STREAM_A);
    for (int n = 0; n < PICTURES; n++) {
        CHECK(s_info[n].key == (n % 5 == 0) && s_info[n].qp == 26, "picture %d: key %d, qp %d", n, s_info[n].key,
              s_info[n].qp);
        CHECK(s_info[n].intra + s_info[n].inter + s_info[n].skipped == 30, "picture %d: %d + %d + %d macroblocks of 30", n,
              s_info[n].intra, s_info[n].inter, s_info[n].skipped);
    }
    /* The other pictures use all three kinds of macroblock. */
    CHECK(s_sum[OF_OTHERS].intra > 0 && s_sum[OF_OTHERS].inter > 0 && s_sum[OF_OTHERS].skipped > 0,
          "the pictures between the key pictures have %d intra, %d inter, %d skipped", s_sum[OF_OTHERS].intra,
          s_sum[OF_OTHERS].inter, s_sum[OF_OTHERS].skipped);
    CHECK(s_sum[OF_KEY].plain + s_sum[OF_OTHERS].plain + s_sum[OF_KEY].squeezed +
          s_sum[OF_OTHERS].squeezed == 0, "macroblocks went as plain samples or were squeezed");
    golden_compare(STREAM_A);
}

TEST_CASE("h264e: golden stream B: no last picture, threshold 2, qp 30, 72 lines", "[h264e]")
{
    golden(STREAM_B);
    CHECK(s_info[0].key && s_info[0].intra == 30, "picture 0: key %d, %d intra of 30", s_info[0].key, s_info[0].intra);
    /* Without the last picture nothing can be sent as a difference from it. */
    CHECK(s_sum[OF_OTHERS].inter == 0 && s_sum[OF_OTHERS].intra > 0 && s_sum[OF_OTHERS].skipped > 0,
          "the pictures after the key picture have %d intra, %d inter, %d skipped", s_sum[OF_OTHERS].intra,
          s_sum[OF_OTHERS].inter, s_sum[OF_OTHERS].skipped);
    golden_compare(STREAM_B);
}

TEST_CASE("h264e: golden stream C: no last picture, any difference counts, loop filter on", "[h264e]")
{
    golden(STREAM_C);
    CHECK(s_info[0].key && s_info[6].key && !s_info[5].key, "key pictures: %d %d %d, due at 0 and 6 only", s_info[0].key,
          s_info[5].key, s_info[6].key);
    CHECK(s_sum[OF_OTHERS].inter == 0 && s_sum[OF_OTHERS].intra > 0 && s_sum[OF_OTHERS].skipped > 0,
          "the pictures between the key pictures have %d intra, %d inter, %d skipped", s_sum[OF_OTHERS].intra,
          s_sum[OF_OTHERS].inter, s_sum[OF_OTHERS].skipped);
    golden_compare(STREAM_C);
}

TEST_CASE("h264e: golden stream D: a size to aim for moves the quantiser", "[h264e]")
{
    golden(STREAM_D);
    bool rose = false, fell = false;
    for (int n = 0; n < PICTURES; n++) {
        CHECK(s_info[n].qp >= 22 && s_info[n].qp <= 40, "picture %d was quantised with %d, outside 22 to 40", n,
              s_info[n].qp);
        rose = rose || (n > 0 && s_info[n].qp > s_info[n - 1].qp);
        fell = fell || (n > 0 && s_info[n].qp < s_info[n - 1].qp);
    }
    CHECK(s_info[0].qp == 22 && rose && fell, "qp started at %d, rose: %d, fell: %d; it starts at 22 and does both",
          s_info[0].qp, rose, fell);
    golden_compare(STREAM_D);
}

TEST_CASE("h264e: golden stream E: a buffer too small squeezes macroblocks, and the pictures fit", "[h264e]")
{
    golden(STREAM_E);
    for (int n = 0; n < PICTURES; n++) {
        CHECK(s_len[n] <= 300, "picture %d has %u bytes in a buffer of 300", n, (unsigned)s_len[n]);
    }
    CHECK(s_sum[OF_KEY].squeezed > 0 && s_sum[OF_OTHERS].squeezed > 0,
          "squeezed: %d macroblocks in key pictures, %d in the others", s_sum[OF_KEY].squeezed,
          s_sum[OF_OTHERS].squeezed);
    golden_compare(STREAM_E);
}

TEST_CASE("h264e: golden stream F: strong noise at qp 10 goes as plain samples", "[h264e]")
{
    golden(STREAM_F);
    CHECK(s_sum[OF_KEY].plain > 0 && s_sum[OF_OTHERS].plain > 0,
          "plain: %d macroblocks in key pictures, %d in the others", s_sum[OF_KEY].plain, s_sum[OF_OTHERS].plain);
    CHECK(s_sum[OF_KEY].squeezed + s_sum[OF_OTHERS].squeezed == 0, "macroblocks were squeezed");
    golden_compare(STREAM_F);
}

TEST_CASE("h264e: golden stream G: 160 x 120 with the last picture kept, as the header shows", "[h264e]")
{
    /* 33 KB and 8 KB from the heap, with room for the guards. */
    const size_t memory_bytes = GUARD + 1 + H264E_BYTES(160, 120, true) + GUARD, out_bytes = GUARD + 8192 + GUARD;
    uint8_t *memory = malloc(memory_bytes), *out = malloc(out_bytes);
    bool ok = memory != NULL && out != NULL;
    if (!ok) {
        snprintf(s_msg, sizeof(s_msg), "no memory: %u and %u bytes were asked for", (unsigned)memory_bytes,
                 (unsigned)out_bytes);
    }
    ok = ok && golden_run(STREAM_G, memory, memory_bytes, out, out_bytes);
    free(memory);
    free(out);
    TEST_ASSERT_TRUE_MESSAGE(ok, s_msg);
    CHECK(s_info[0].key && s_info[0].intra == 80 && s_sum[OF_OTHERS].skipped > 7 * 40,
          "picture 0: key %d, %d intra of 80; later pictures: %d skipped of 560", s_info[0].key, s_info[0].intra,
          s_sum[OF_OTHERS].skipped);
    CHECK(s_sum[OF_KEY].squeezed + s_sum[OF_OTHERS].squeezed == 0, "macroblocks were squeezed");
    golden_compare(STREAM_G);
}

/* ---- Behaviour ----------------------------------------------------------- */

TEST_CASE("h264e: a picture that did not change costs a few bytes", "[h264e]")
{
    const h264e_config_t cfg = { .width = 96, .height = 80, .qp = 26, .reference = true };
    const shot_t shot = { .width = 96, .height = 80, .noise = 1 };
    uint8_t *const out = s_out + GUARD;
    h264e_picture_t info;
    h264e_t *enc = h264e_init(&cfg, s_memory, sizeof(s_memory));
    TEST_ASSERT_NOT_NULL_MESSAGE(enc, "h264e_init refused 96 x 80");
    size_t len = encode(enc, &shot, false, out, OUT_BYTES, &info);
    CHECK(len > 100 && info.key && info.intra == 30, "the key picture: %u bytes, key %d, %d intra of 30", (unsigned)len,
          info.key, info.intra);
    /* The same bytes again, three times. */
    for (int n = 1; n < 4; n++) {
        len = encode(enc, &shot, false, out, OUT_BYTES, &info);
        CHECK(len > 0 && len <= 8 && !info.key && info.skipped == 30 && info.inter == 0 && info.intra == 0,
              "picture %d: %u bytes, key %d, %d skipped, %d inter, %d intra of 30", n, (unsigned)len, info.key,
              info.skipped, info.inter, info.intra);
        TEST_ASSERT_EQUAL_HEX8_MESSAGE(0x41, out[0], "the picture's first byte");
    }
}

TEST_CASE("h264e: a small change in one macroblock is sent as a difference", "[h264e]")
{
    const h264e_config_t cfg = { .width = 96, .height = 80, .qp = 26, .reference = true };
    const shot_t before = { .width = 96, .height = 80, .noise = 1 };
    const shot_t after = { .width = 96, .height = 80, .noise = 1, .touched = true };
    uint8_t *const out = s_out + GUARD;
    h264e_picture_t info;
    h264e_t *enc = h264e_init(&cfg, s_memory, sizeof(s_memory));
    TEST_ASSERT_NOT_NULL_MESSAGE(enc, "h264e_init refused 96 x 80");
    size_t key_len = encode(enc, &before, false, out, OUT_BYTES, &info);
    CHECK(key_len > 0 && info.key, "the key picture: %u bytes, key %d", (unsigned)key_len, info.key);
    size_t len = encode(enc, &after, false, out, OUT_BYTES, &info);
    CHECK(len > 8 && len < key_len / 4 && !info.key && info.inter >= 1 && info.intra == 0 && info.skipped >= 27 &&
          info.inter + info.skipped == 30,
          "the touched picture: %u bytes after a key picture of %u, key %d, %d inter, %d intra, %d skipped of 30",
          (unsigned)len, (unsigned)key_len, info.key, info.inter, info.intra, info.skipped);
    /* And back: the macroblock is sent once more, then nothing. */
    len = encode(enc, &before, false, out, OUT_BYTES, &info);
    CHECK(len > 8 && info.inter + info.intra >= 1 && info.skipped >= 27,
          "the picture as before: %u bytes, %d inter, %d intra, %d skipped of 30", (unsigned)len, info.inter, info.intra,
          info.skipped);
    len = encode(enc, &before, false, out, OUT_BYTES, &info);
    CHECK(len > 0 && len <= 8 && info.skipped == 30, "the same again: %u bytes, %d skipped of 30", (unsigned)len,
          info.skipped);
}

TEST_CASE("h264e: without the last picture, noise of 1 on a flat picture is not sent", "[h264e]")
{
    const h264e_config_t cfg = { .width = 96, .height = 72, .qp = 30, .reference = false, .threshold = 2 };
    uint8_t *const out = s_out + GUARD;
    h264e_picture_t info;
    h264e_t *enc = h264e_init(&cfg, s_memory, sizeof(s_memory));
    TEST_ASSERT_NOT_NULL_MESSAGE(enc, "h264e_init refused 96 x 72");
    for (int n = 0; n < 6; n++) {
        const shot_t shot = { .width = 96, .height = 72, .n = (uint16_t)n, .noise = 1, .flat = true };
        size_t len = encode(enc, &shot, false, out, OUT_BYTES, &info);
        if (n == 0) {
            CHECK(len > 0 && info.key && info.intra == 30, "the key picture: %u bytes, key %d, %d intra of 30", (unsigned)len,
                  info.key, info.intra);
        } else {
            CHECK(len > 0 && len <= 8 && !info.key && info.skipped == 30, "picture %d: %u bytes, key %d, %d skipped of 30", n,
                  (unsigned)len, info.key, info.skipped);
        }
    }
    /* A real change is sent: the scene in place of the grey. */
    const shot_t scene = { .width = 96, .height = 72, .noise = 1 };
    size_t len = encode(enc, &scene, false, out, OUT_BYTES, &info);
    CHECK(len > 100 && !info.key && info.intra == 30, "the scene after the grey: %u bytes, key %d, %d intra of 30",
          (unsigned)len, info.key, info.intra);
}

TEST_CASE("h264e: the parameter sets fit H264E_PARAM_MAX and start with 0x67 and 0x68", "[h264e]")
{
    static const h264e_config_t SET[] = {
        { .width = 16, .height = 16, .reference = true },
        { .width = 64, .height = 48, .reference = true },
        { .width = 96, .height = 72, .reference = false, .deblock = true },
        { .width = 160, .height = 120, .reference = false },
        { .width = 320, .height = 240, .qp = 51, .reference = false },
        { .width = 2048, .height = 18, .qp = 10, .reference = false },
    };
    uint8_t last_sps[H264E_PARAM_MAX] = { 0 };
    for (size_t i = 0; i < sizeof(SET) / sizeof(SET[0]); i++) {
        uint8_t sps[H264E_PARAM_MAX + GUARD], pps[H264E_PARAM_MAX + GUARD];
        h264e_t *enc = h264e_init(&SET[i], s_memory, sizeof(s_memory));
        CHECK(enc != NULL, "%d x %d was refused", SET[i].width, SET[i].height);
        memset(sps, GUARD_BYTE, sizeof(sps));
        memset(pps, GUARD_BYTE, sizeof(pps));
        size_t sps_len = h264e_sps(enc, sps), pps_len = h264e_pps(enc, pps);
        CHECK(sps_len >= 8 && sps_len <= H264E_PARAM_MAX && sps[0] == 0x67 && sps[1] == 66,
              "%d x %d: the first set has %u bytes and starts with 0x%02X 0x%02X", SET[i].width, SET[i].height,
              (unsigned)sps_len, sps[0], sps[1]);
        CHECK(pps_len >= 4 && pps_len <= H264E_PARAM_MAX && pps[0] == 0x68,
              "%d x %d: the second set has %u bytes and starts with 0x%02X", SET[i].width, SET[i].height, (unsigned)pps_len,
              pps[0]);
        for (size_t at = 0; at < GUARD; at++) {
            CHECK(sps[sps_len + at] == GUARD_BYTE && pps[pps_len + at] == GUARD_BYTE,
                  "%d x %d: bytes after a parameter set were written", SET[i].width, SET[i].height);
        }
        /* The size is in the first set, so no two of these are the same. */
        CHECK(memcmp(sps, last_sps, H264E_PARAM_MAX) != 0, "%d x %d has the first set of the size before it", SET[i].width,
              SET[i].height);
        memcpy(last_sps, sps, H264E_PARAM_MAX);
    }
}

TEST_CASE("h264e: the quantiser stays between qp and qp_max, and comes back", "[h264e]")
{
    const h264e_config_t cfg = { .width = 96, .height = 80, .qp = 22, .qp_max = 34, .picture_bytes = 60, .reference = true };
    uint8_t *const out = s_out + GUARD;
    bool top = false;
    h264e_t *enc = h264e_init(&cfg, s_memory, sizeof(s_memory));
    TEST_ASSERT_NOT_NULL_MESSAGE(enc, "h264e_init refused 96 x 80");
    TEST_ASSERT_EQUAL_INT_MESSAGE(22, h264e_qp(enc), "the quantiser before the first picture");
    /* Six pictures of the scene with noise, far over 60 bytes each, then a grey one that stays. */
    for (int n = 0; n < 24; n++) {
        const shot_t shot = { .width = 96, .height = 80, .n = (uint16_t)n, .noise = (uint8_t)(n < 6 ? 3 : 0), .flat = n >= 6 };
        h264e_picture_t info;
        int qp = h264e_qp(enc);
        size_t len = encode(enc, &shot, false, out, OUT_BYTES, &info);
        CHECK(len > 0 && info.qp == qp, "picture %d: %u bytes, quantised with %d where h264e_qp() said %d", n, (unsigned)len,
              info.qp, qp);
        qp = h264e_qp(enc);
        CHECK(qp >= 22 && qp <= 34, "after picture %d of %u bytes the quantiser is %d, outside 22 to 34", n, (unsigned)len,
              qp);
        top = top || qp == 34;
        CHECK(n != 5 || top, "after six pictures far over the size aimed for the quantiser is %d, not 34", qp);
    }
    TEST_ASSERT_EQUAL_INT_MESSAGE(22, h264e_qp(enc), "the quantiser after 18 pictures in which nothing changed");
}

/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/* fmp4 implementation: the boxes of a fragmented MP4 file with one H.264
 * video track (ISO/IEC 14496-12 and 14496-15). A box is a 4-byte size, a
 * 4-letter name, and its contents, which may be more boxes. */

#include "fmp4.h"

#include <string.h>

#define TRACK_ID  1

typedef struct {
    uint8_t *out;
    size_t cap;
    size_t len;         /* keeps counting past cap, so a buffer that is too small is noticed */
} writer_t;

static void put8(writer_t *w, unsigned value)
{
    if (w->len < w->cap) {
        w->out[w->len] = (uint8_t)value;
    }
    w->len++;
}

static void put16(writer_t *w, unsigned value)
{
    put8(w, value >> 8);
    put8(w, value);
}

static void put32(writer_t *w, uint32_t value)
{
    put16(w, value >> 16);
    put16(w, value & 0xFFFF);
}

static void put_zeros(writer_t *w, int count)
{
    while (count-- > 0) {
        put8(w, 0);
    }
}

static void put_bytes(writer_t *w, const void *data, size_t len)
{
    const uint8_t *p = data;
    while (len-- > 0) {
        put8(w, *p++);
    }
}

/* Start a box; returns where it starts, for box_end(). */
static size_t box(writer_t *w, const char *name)
{
    size_t start = w->len;
    put32(w, 0);                    /* the size, filled in by box_end() */
    put_bytes(w, name, 4);
    return start;
}

/* A box that begins with a version and flags. */
static size_t full_box(writer_t *w, const char *name, unsigned version, uint32_t flags)
{
    size_t start = box(w, name);
    put32(w, ((uint32_t)version << 24) | flags);
    return start;
}

static void box_end(writer_t *w, size_t start)
{
    uint32_t size = (uint32_t)(w->len - start);
    if (start + 4 <= w->cap) {
        w->out[start] = (uint8_t)(size >> 24);
        w->out[start + 1] = (uint8_t)(size >> 16);
        w->out[start + 2] = (uint8_t)(size >> 8);
        w->out[start + 3] = (uint8_t)size;
    }
}

/* "Show the picture as it is": the unity matrix that movie and track headers carry. */
static void put_matrix(writer_t *w)
{
    static const uint32_t matrix[9] = { 0x00010000, 0, 0, 0, 0x00010000, 0, 0, 0, 0x40000000 };
    for (int i = 0; i < 9; i++) {
        put32(w, matrix[i]);
    }
}

size_t fmp4_init_segment(const fmp4_config_t *cfg, uint8_t *out, size_t cap)
{
    writer_t w = { .out = out, .cap = cap };
    if (cfg == NULL || out == NULL || cfg->sps == NULL || cfg->sps_len < 4 || cfg->pps == NULL ||
        cfg->pps_len == 0 || cfg->timescale == 0) {
        return 0;
    }

    size_t ftyp = box(&w, "ftyp");
    put_bytes(&w, "isom", 4);               /* major brand */
    put32(&w, 0x200);                       /* its version */
    put_bytes(&w, "isomiso5avc1mp41", 16);  /* also readable as these */
    box_end(&w, ftyp);

    size_t moov = box(&w, "moov");

    size_t mvhd = full_box(&w, "mvhd", 0, 0);
    put32(&w, 0);                           /* creation time */
    put32(&w, 0);                           /* modification time */
    put32(&w, cfg->timescale);
    put32(&w, 0);                           /* duration: not known, the fragments carry it */
    put32(&w, 0x00010000);                  /* playback rate 1.0 */
    put16(&w, 0x0100);                      /* volume 1.0 */
    put_zeros(&w, 10);
    put_matrix(&w);
    put_zeros(&w, 24);
    put32(&w, TRACK_ID + 1);                /* next track id */
    box_end(&w, mvhd);

    size_t trak = box(&w, "trak");

    size_t tkhd = full_box(&w, "tkhd", 0, 3);   /* flags: enabled, part of the movie */
    put32(&w, 0);                           /* creation time */
    put32(&w, 0);                           /* modification time */
    put32(&w, TRACK_ID);
    put32(&w, 0);
    put32(&w, 0);                           /* duration */
    put_zeros(&w, 8);
    put16(&w, 0);                           /* layer */
    put16(&w, 0);                           /* alternate group */
    put16(&w, 0);                           /* volume: none, this is video */
    put16(&w, 0);
    put_matrix(&w);
    put32(&w, (uint32_t)cfg->width << 16);  /* width and height as 16.16 fixed point */
    put32(&w, (uint32_t)cfg->height << 16);
    box_end(&w, tkhd);

    size_t mdia = box(&w, "mdia");

    size_t mdhd = full_box(&w, "mdhd", 0, 0);
    put32(&w, 0);                           /* creation time */
    put32(&w, 0);                           /* modification time */
    put32(&w, cfg->timescale);
    put32(&w, 0);                           /* duration */
    put16(&w, 0x55C4);                      /* language: undetermined */
    put16(&w, 0);
    box_end(&w, mdhd);

    size_t hdlr = full_box(&w, "hdlr", 0, 0);
    put32(&w, 0);
    put_bytes(&w, "vide", 4);               /* a video track */
    put_zeros(&w, 12);
    put_bytes(&w, "VideoHandler", 13);      /* name, with its final 0 */
    box_end(&w, hdlr);

    size_t minf = box(&w, "minf");

    size_t vmhd = full_box(&w, "vmhd", 0, 1);
    put_zeros(&w, 8);                       /* graphics mode, colour */
    box_end(&w, vmhd);

    size_t dinf = box(&w, "dinf");
    size_t dref = full_box(&w, "dref", 0, 0);
    put32(&w, 1);                           /* one entry */
    size_t url = full_box(&w, "url ", 0, 1);    /* flag: the data is in this file */
    box_end(&w, url);
    box_end(&w, dref);
    box_end(&w, dinf);

    size_t stbl = box(&w, "stbl");

    size_t stsd = full_box(&w, "stsd", 0, 0);
    put32(&w, 1);                           /* one sample description */
    size_t avc1 = box(&w, "avc1");
    put_zeros(&w, 6);
    put16(&w, 1);                           /* data reference index */
    put_zeros(&w, 16);
    put16(&w, cfg->width);
    put16(&w, cfg->height);
    put32(&w, 0x00480000);                  /* 72 dpi across */
    put32(&w, 0x00480000);                  /* 72 dpi down */
    put32(&w, 0);
    put16(&w, 1);                           /* one picture per sample */
    put_zeros(&w, 32);                      /* encoder name: none */
    put16(&w, 0x0018);                      /* colour depth 24 */
    put16(&w, 0xFFFF);
    size_t avcc = box(&w, "avcC");
    put8(&w, 1);                            /* version of this record */
    put8(&w, cfg->sps[1]);                  /* profile */
    put8(&w, cfg->sps[2]);                  /* profile compatibility */
    put8(&w, cfg->sps[3]);                  /* level */
    put8(&w, 0xFF);                         /* NAL unit lengths take 4 bytes */
    put8(&w, 0xE1);                         /* one sequence parameter set */
    put16(&w, (unsigned)cfg->sps_len);
    put_bytes(&w, cfg->sps, cfg->sps_len);
    put8(&w, 1);                            /* one picture parameter set */
    put16(&w, (unsigned)cfg->pps_len);
    put_bytes(&w, cfg->pps, cfg->pps_len);
    box_end(&w, avcc);
    box_end(&w, avc1);
    box_end(&w, stsd);

    /* The sample tables are empty: the samples are described in the fragments. */
    size_t stts = full_box(&w, "stts", 0, 0);
    put32(&w, 0);
    box_end(&w, stts);
    size_t stsc = full_box(&w, "stsc", 0, 0);
    put32(&w, 0);
    box_end(&w, stsc);
    size_t stsz = full_box(&w, "stsz", 0, 0);
    put32(&w, 0);
    put32(&w, 0);
    box_end(&w, stsz);
    size_t stco = full_box(&w, "stco", 0, 0);
    put32(&w, 0);
    box_end(&w, stco);

    box_end(&w, stbl);
    box_end(&w, minf);
    box_end(&w, mdia);
    box_end(&w, trak);

    size_t mvex = box(&w, "mvex");          /* "fragments follow" */
    size_t trex = full_box(&w, "trex", 0, 0);
    put32(&w, TRACK_ID);
    put32(&w, 1);                           /* default sample description */
    put32(&w, 0);                           /* default duration, size and flags: given in each fragment */
    put32(&w, 0);
    put32(&w, 0);
    box_end(&w, trex);
    box_end(&w, mvex);

    box_end(&w, moov);
    return (w.len <= cap) ? w.len : 0;
}

void fmp4_fragment_head(uint8_t out[FMP4_FRAGMENT_HEAD], uint32_t sequence, uint64_t decode_time,
                        uint32_t duration, uint32_t size, bool key)
{
    writer_t w = { .out = out, .cap = FMP4_FRAGMENT_HEAD };

    size_t moof = box(&w, "moof");

    size_t mfhd = full_box(&w, "mfhd", 0, 0);
    put32(&w, sequence);
    box_end(&w, mfhd);

    size_t traf = box(&w, "traf");

    size_t tfhd = full_box(&w, "tfhd", 0, 0x020000);    /* offsets count from the start of this moof */
    put32(&w, TRACK_ID);
    box_end(&w, tfhd);

    size_t tfdt = full_box(&w, "tfdt", 1, 0);           /* version 1: a 64-bit time */
    put32(&w, (uint32_t)(decode_time >> 32));
    put32(&w, (uint32_t)decode_time);
    box_end(&w, tfdt);

    /* One sample, with its data offset, duration, size and flags. */
    size_t trun = full_box(&w, "trun", 0, 0x000701);
    put32(&w, 1);                           /* sample count */
    put32(&w, FMP4_FRAGMENT_HEAD);          /* where the sample starts: right after the mdat header */
    put32(&w, duration);
    put32(&w, size);
    put32(&w, key ? 0x02000000u             /* depends on no other picture */
                  : 0x01010000u);           /* depends on others; not a point to start at */
    box_end(&w, trun);

    box_end(&w, traf);
    box_end(&w, moof);

    put32(&w, 8 + size);                    /* mdat: the picture follows */
    put_bytes(&w, "mdat", 4);
}

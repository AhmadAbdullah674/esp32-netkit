/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/*
 * fmp4 - wraps H.264 video in fragmented MP4, the form of .mp4 that can be
 * sent while it is being made.
 *
 * A stream is one "init segment" (what the video is: size, H.264
 * parameter sets), then one fragment for every picture:
 *
 *     n = fmp4_init_segment(&cfg, buf, sizeof(buf));        send n bytes
 *     for each picture:
 *         fmp4_fragment_head(head, seq, time, duration, size, key);
 *         send head (FMP4_FRAGMENT_HEAD bytes), then the picture (size bytes)
 *
 * MP4 puts the size in front of everything, so a picture's size must be
 * known before its first byte is sent. The picture is its NAL units, each
 * preceded by its length as 4 bytes, most significant first.
 *
 * A viewer can start at any init segment followed by a fragment that
 * holds a key picture.
 *
 * Pure C, no operating system calls.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FMP4_INIT_MAX       768     /* enough for any init segment made here */
#define FMP4_FRAGMENT_HEAD  108     /* bytes before the picture in each fragment */

typedef struct {
    uint16_t width, height;     /* of the picture shown, in pixels */
    uint32_t timescale;         /* time units in a second, e.g. 1000 */
    const uint8_t *sps;         /* H.264 sequence parameter set (NAL unit, no start code) */
    size_t sps_len;
    const uint8_t *pps;         /* H.264 picture parameter set */
    size_t pps_len;
} fmp4_config_t;

/* Write the init segment. Returns its length, or 0 if it does not fit. */
size_t fmp4_init_segment(const fmp4_config_t *cfg, uint8_t *out, size_t cap);

/*
 * Write what precedes one picture.
 *   sequence     1 for the first fragment, then counting up
 *   decode_time  when the picture is due, in timescale units from the start
 *   duration     how long it is shown, in timescale units
 *   size         of the picture in bytes
 *   key          a key picture: a viewer can start here
 */
void fmp4_fragment_head(uint8_t out[FMP4_FRAGMENT_HEAD], uint32_t sequence, uint64_t decode_time,
                        uint32_t duration, uint32_t size, bool key);

#ifdef __cplusplus
}
#endif

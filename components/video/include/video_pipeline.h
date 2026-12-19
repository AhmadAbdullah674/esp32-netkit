/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/*
 * video_pipeline - turns frames into a video stream.
 *
 *     frame source  ->  4:2:0 macroblocks  ->  H.264 (I_PCM)  ->  fragmented MP4  ->  sink
 *     (frame_src.h)                            (h264_ipcm.h)      (fmp4.h)            (video_sink.h)
 *
 * The source and the sink are given from outside, so the same pipeline
 * runs with a camera or with test frames, whatever the sink does with it.
 *
 *     video_config_t cfg = { .src = frame_src_synth(160, 120, 5), .sink = my_sink, .skip = true };
 *     video_pipeline_t *video = video_pipeline_create(&cfg);
 *     for (;;) {
 *         if (video_pipeline_step(video) != VIDEO_PICTURE) {
 *             osal_sleep_ms(100);
 *         }
 *     }
 *
 * Each step takes one frame from the source, 16 lines at a time, and
 * writes one picture to the sink. No frame is ever held whole.
 *
 * Key pictures carry every sample (a 160 x 120 picture is 31 KB, 320 x 240
 * is 116 KB). With `skip` on, the pictures in between carry only the
 * parts that changed; those are collected in a buffer first, because
 * their size is not known beforehand. When more changes than the buffer
 * holds, the rest waits and the next picture is a key picture.
 *
 * Memory, for 160 x 120 with skip: about 22 KB (16 lines of the source
 * 5 KB, output buffer 3 KB, changed parts 12 KB, 16 bytes for each of the
 * 80 macroblocks, 1 KB for the rest).
 *
 * Pure C, no operating system calls: the task, the waiting and the clock
 * belong to the caller and to the source.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "frame_src.h"
#include "video_sink.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    frame_src_t *src;           /* opened by the pipeline; width must be a multiple of 16, height even */
    video_sink_t *sink;
    bool skip;                  /* send only what changed between key pictures */
    uint8_t threshold;          /* how far a part's average brightness or colour may move (0..255)
                                 * before it counts as changed. 0: any difference. A camera needs
                                 * 2 or 3, or its noise changes every part of every picture. */
    uint16_t key_interval;      /* pictures from one key picture to the next at most; 0: 50 */
    uint32_t skip_buffer;       /* bytes for the changed parts of one picture; 0: 12000 */
} video_config_t;

typedef enum {
    VIDEO_PICTURE,      /* one picture went to the sink */
    VIDEO_IDLE,         /* nobody is watching: nothing was done */
    VIDEO_NO_FRAME,     /* the source failed (see frame_src_last_error()); call again to retry */
} video_result_t;

typedef struct {
    uint32_t pictures;          /* written to the sink */
    uint32_t key_pictures;      /* of those, key pictures */
    uint32_t bytes;             /* written to the sink */
    uint32_t parts_sent;        /* macroblocks sent in pictures that were not key pictures */
    uint32_t parts_skipped;     /* macroblocks left out because they had not changed */
    uint32_t parts_held;        /* macroblocks that changed but found no room in the buffer */
    uint32_t source_failures;
    uint32_t last_bytes;        /* size of the last picture */
} video_stats_t;

typedef struct video_pipeline video_pipeline_t;

/* Opens the source and gives the init segment to the sink. Returns NULL
 * on failure (see video_last_error()). */
video_pipeline_t *video_pipeline_create(const video_config_t *cfg);

/* Take one frame from the source and write one picture to the sink. */
video_result_t video_pipeline_step(video_pipeline_t *video);

void video_pipeline_get_info(const video_pipeline_t *video, frame_info_t *info);
void video_pipeline_get_stats(const video_pipeline_t *video, video_stats_t *stats);

/* Frees the pipeline. The source and the sink stay the caller's. */
void video_pipeline_destroy(video_pipeline_t *video);

/* Why video_pipeline_create() returned NULL. */
const char *video_last_error(void);

#ifdef __cplusplus
}
#endif

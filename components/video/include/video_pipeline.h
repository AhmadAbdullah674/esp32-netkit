/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/*
 * video_pipeline - turns frames into a video stream.
 *
 *     frame source  ->  4:2:0 macroblocks  ->  H.264            ->  fragmented MP4  ->  sink
 *     (frame_src.h)                            (h264_ipcm.h or      (fmp4.h)            (video_sink.h)
 *                                               h264e.h)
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
 * There are two ways to write the pictures (`codec`):
 *
 * VIDEO_CODEC_PLAIN, the default, sends every sample as it is (h264_ipcm).
 * Key pictures carry every sample (a 160 x 120 picture is 31 KB, 320 x 240
 * is 116 KB) and go straight through to the sink. With `skip` on, the
 * pictures in between carry only the parts that changed; those are
 * collected in a buffer first, because their size is not known
 * beforehand. When more changes than the buffer holds, the rest waits and
 * the next picture is a key picture.
 *
 * VIDEO_CODEC_H264 compresses (h264e): add `.codec = VIDEO_CODEC_H264` to
 * the settings above. Nobody knows the size of a compressed picture
 * before its last line, so every picture, key picture or not, is written
 * into a buffer whole and goes to the sink from there. With `skip` on and
 * enough memory (`encoder_memory`) the encoder keeps the last picture and
 * sends what differs from it. Without that memory it works as the plain
 * codec does: a part that changed is sent anew, the others are left out.
 * A picture that outgrows the buffer is still a valid picture: the parts
 * that found no room are flat in a key picture and stay as they were in
 * the others, and the next pictures mend them. h264e was checked on a
 * computer against ffmpeg (tools/h264e_check.py and, with this pipeline
 * around it, tools/h264e_pipeline_check.py); it has not run on the ESP32.
 *
 * Memory for 160 x 120 with skip, calculated from the sizes asked for,
 * not measured:
 *   plain   about 22 KB: 16 lines of the source 5 KB, output buffer 3 KB,
 *           changed parts 12 KB, 16 bytes for each of the 80 macroblocks,
 *           1 KB for the rest.
 *   h264    about 46 KB: 16 lines of the source 5 KB, the encoder with the
 *           last picture 33 KB, one compressed picture 6.5 KB, 1 KB for
 *           the rest.
 * For 320 x 240 with the compressed codec, also calculated: about 45 KB
 * (16 lines 10 KB, the encoder without the last picture 8 KB, because
 * with it it would take 118 KB, one compressed picture 26 KB, 1 KB for
 * the rest).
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

typedef enum {
    VIDEO_CODEC_PLAIN,      /* h264_ipcm: every sample as it is. The default */
    VIDEO_CODEC_H264,       /* h264e: compressed */
} video_codec_t;

typedef struct {
    frame_src_t *src;           /* opened by the pipeline; width must be a multiple of 16, height even */
    video_sink_t *sink;
    bool skip;                  /* send only what changed between key pictures. Off: every picture
                                 * is a key picture */
    uint8_t threshold;          /* how far a part's average brightness or colour may move (0..255)
                                 * before it counts as changed. 0: any difference. A camera needs
                                 * 2 or 3, or its noise changes every part of every picture.
                                 * Not used by VIDEO_CODEC_H264 while its encoder keeps the last
                                 * picture: the quantiser (`qp`) then decides what is noise. */
    uint16_t key_interval;      /* pictures from one key picture to the next at most; 0: 50 */
    uint32_t skip_buffer;       /* VIDEO_CODEC_PLAIN: bytes for the changed parts of one picture;
                                 * 0: 12000 */
    uint8_t codec;              /* video_codec_t */
    uint8_t qp;                 /* VIDEO_CODEC_H264: h264e_config_t.qp, 10 (fine, many bits) to 51
                                 * (coarse); 0: its default, 26 */
    uint32_t picture_bytes;     /* VIDEO_CODEC_H264: h264e_config_t.picture_bytes, the size to aim
                                 * for in bytes for a picture that is not a key picture; the
                                 * quantiser rises above `qp` while pictures are larger. 0: none */
    uint32_t encoder_memory;    /* VIDEO_CODEC_H264: the most bytes the encoder may take. 0: 48000.
                                 * If H264E_BYTES(width, height, true) fits and `skip` is on, the
                                 * encoder keeps the last picture (`reference`); otherwise it works
                                 * without, with `threshold` and the decoder's loop filter on
                                 * (`deblock`). 160 x 120 fits the default, 320 x 240 does not */
    uint32_t picture_buffer;    /* VIDEO_CODEC_H264: bytes for one compressed picture; 0: a third of
                                 * the picture's pixels count in bytes (width * height / 3), but at
                                 * least H264E_PICTURE_MIN + 1024 and at most 48000. A value below
                                 * what the encoder accepts is raised to that */
} video_config_t;

typedef enum {
    VIDEO_PICTURE,      /* one picture went to the sink */
    VIDEO_IDLE,         /* nobody is watching: nothing was done */
    VIDEO_NO_FRAME,     /* the source failed (see frame_src_last_error()); call again to retry */
} video_result_t;

/* The three counts of parts (macroblocks, 16 x 16 pixels) are of the
 * pictures that were not key pictures with VIDEO_CODEC_PLAIN, and of all
 * pictures with VIDEO_CODEC_H264, where parts_sent + parts_skipped is the
 * number of pictures times the macroblocks of one. */
typedef struct {
    uint32_t pictures;          /* written to the sink */
    uint32_t key_pictures;      /* of those, key pictures */
    uint32_t bytes;             /* written to the sink */
    uint32_t parts_sent;        /* macroblocks sent */
    uint32_t parts_skipped;     /* macroblocks left out because they had not changed */
    uint32_t parts_held;        /* plain: macroblocks that changed but found no room in the buffer.
                                 * h264: macroblocks written in their shortest form because the
                                 * picture's buffer ran short; they are in one of the two counts
                                 * above as well */
    uint32_t source_failures;   /* frames the source did not deliver whole, and pictures the
                                 * encoder did not finish */
    uint32_t last_bytes;        /* size of the last picture */
    uint8_t last_qp;            /* VIDEO_CODEC_H264: the quantiser of the last picture */
    uint8_t codec;              /* video_codec_t: the one that runs */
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

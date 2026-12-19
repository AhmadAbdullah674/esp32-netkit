/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/*
 * video_sink - where the finished video stream goes.
 *
 * The pipeline hands its output to a sink and does not care what the sink
 * does with it: serve it to players over HTTP (stream_http), or write it
 * to a file.
 *
 * The stream is fragmented MP4: one init segment, which says what the
 * video is, then one unit for every picture. A unit is complete in
 * itself; a viewer can start with the init segment followed by any unit
 * that holds a key picture.
 *
 *     init(sink, data, len)            once, before the first unit
 *     begin(sink, key, total_len)      a unit starts; its size is known
 *     write(sink, data, len)           as often as needed, total_len in all
 *     end(sink)                        the unit is complete
 *
 * The size comes first because the pictures are not held in memory: a
 * sink that must send a length before the data can do so at begin().
 *
 * All calls come from the one task that runs the pipeline.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct video_sink video_sink_t;

struct video_sink {
    /* The init segment. The data stays valid as long as the pipeline lives;
     * when the pipeline is destroyed, this is called with NULL and 0. */
    void (*init)(video_sink_t *sink, const uint8_t *data, size_t len);

    void (*begin)(video_sink_t *sink, bool key, size_t total_len);
    void (*write)(video_sink_t *sink, const uint8_t *data, size_t len);
    void (*end)(video_sink_t *sink);

    /* Is anybody taking the stream? While not, the pipeline makes no
     * pictures. NULL: always. */
    bool (*wanted)(video_sink_t *sink);

    /* Asked before every picture: must the next one be a key picture (a
     * new viewer has arrived)? Answers true once per need. NULL: never. */
    bool (*key_wanted)(video_sink_t *sink);
};

#ifdef __cplusplus
}
#endif

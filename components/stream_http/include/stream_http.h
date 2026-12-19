/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/*
 * stream_http - serves the video stream to players over HTTP.
 *
 * A video sink (video_sink.h) for the pipeline, and a handler for the
 * HTTP server (net_http_server.h). A player that opens the address gets
 * the stream as one endless .mp4 download:
 *
 *     static const http_route_t routes[] = {
 *         { "GET", "/stream.mp4", stream_http_handler, NULL },
 *     };
 *     ...
 *     video_config_t cfg = { .src = src, .sink = stream_http_sink() };
 *
 *     ffplay http://<device>:8080/stream.mp4
 *
 * Each viewer starts at the next key picture; the sink asks the pipeline
 * for one when a viewer arrives. Up to STREAM_HTTP_VIEWERS at a time;
 * one more gets status 503.
 *
 * The pictures go from the pipeline's task straight to each viewer's
 * connection: nothing is queued or copied. So a viewer on a slow network
 * slows the pipeline down, and one that takes nothing for the server's
 * timeout_ms is dropped. Choose a short timeout_ms (2 to 3 seconds) for
 * the server that streams.
 *
 * To send the stream somewhere else, write another sink; the pipeline
 * does not change.
 */
#pragma once

#include "net_http_server.h"
#include "video_sink.h"

#ifdef __cplusplus
extern "C" {
#endif

#ifndef STREAM_HTTP_VIEWERS
#define STREAM_HTTP_VIEWERS  2
#endif

/* The sink to give to video_pipeline_create(). There is one. */
video_sink_t *stream_http_sink(void);

/* Route handler: the stream, for as long as the viewer stays. */
void stream_http_handler(http_req_t *req, void *arg);

/* Viewers connected right now. Never waits. */
int stream_http_viewers(void);

#ifdef __cplusplus
}
#endif

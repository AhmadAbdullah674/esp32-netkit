/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/*
 * camera_streamer - live video from this device, playable as it is made.
 *
 *     frames  ->  H.264 without compression  ->  fragmented MP4  ->  HTTP
 *
 * Watch it from a computer on the same network:
 *
 *     ffplay -fflags nobuffer http://<device address>:8080/stream.mp4
 *
 * Where the frames come from is the setting video.src (stored on the
 * board through the setup prompt, e.g. "./run.sh camera_streamer set-source"):
 *
 *     (not set), pattern     a test pattern made on the device
 *     http://<address>:8090  frames from a computer (tools/frame_server.py)
 *     camera                 the camera, once its driver is written
 *
 * Other settings: video.size (default 160x120) and video.fps (5) for the
 * test pattern, video.skip (1: send only what changed between key
 * pictures), video.threshold (0: any change counts).
 *
 * The pipeline does not know which source or which output it has: see
 * frame_src.h and video_sink.h. To send the stream somewhere
 * else, give the pipeline another sink.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "diag.h"
#include "frame_src.h"
#include "net_http_server.h"
#include "net_provision.h"
#include "net_socket.h"
#include "net_wifi.h"
#include "osal.h"
#include "storage.h"
#include "stream_http.h"
#include "video_pipeline.h"

#define PORT            8080
#define VIDEO_STACK     6144
#define VIDEO_PRIORITY  5
#define VIDEO_CORE      1       /* the network stack runs on core 0 */

static video_pipeline_t *s_video;       /* set once by the video task */
static const char *s_source = "none";

/* ---- The video task ---------------------------------------------------- */

static frame_src_t *open_source(void)
{
    char src[96] = "", size[16] = "";
    int width = 160, height = 120;

    storage_kv_get("video.src", src, sizeof(src));
    if (strncmp(src, "http://", 7) == 0) {
        return frame_src_http(src);
    }
    if (strcmp(src, "camera") == 0) {
        return frame_src_camera();
    }
    if (storage_kv_get("video.size", size, sizeof(size))) {
        sscanf(size, "%dx%d", &width, &height);
    }
    return frame_src_synth(width, height, storage_kv_get_int("video.fps", 5));
}

static void video_task(void *arg)
{
    frame_src_t *src = open_source();
    video_pipeline_t *video = NULL;
    (void)arg;

    if (src == NULL) {
        printf("video: no frame source: %s\n", frame_src_last_error());
        return;
    }
    s_source = src->name;

    /* A source on the network may not be up yet: keep trying. */
    const video_config_t cfg = {
        .src = src,
        .sink = stream_http_sink(),
        .skip = storage_kv_get_int("video.skip", 1) != 0,
        .threshold = (uint8_t)storage_kv_get_int("video.threshold", 0),
    };
    while ((video = video_pipeline_create(&cfg)) == NULL) {
        printf("video: cannot start (%s); trying again in 3 s\n", video_last_error());
        osal_sleep_ms(3000);
    }
    frame_info_t info;
    video_pipeline_get_info(video, &info);
    printf("video: %s, %u x %u, %u frames a second\n", src->name, info.width, info.height, info.fps);
    s_video = video;

    uint32_t failures = 0;
    for (;;) {
        switch (video_pipeline_step(video)) {
        case VIDEO_PICTURE:
            failures = 0;
            break;
        case VIDEO_IDLE:                /* nobody is watching */
            osal_sleep_ms(100);
            break;
        case VIDEO_NO_FRAME:
            if (failures++ % 10 == 0) {
                printf("video: no frame: %s\n", frame_src_last_error());
            }
            osal_sleep_ms(500);
            break;
        }
    }
}

/* ---- Web pages --------------------------------------------------------- */

static void page_index(http_req_t *req, void *arg)
{
    static const char page[] =
        "<!doctype html><title>camera_streamer</title>\n"
        "<h3>camera_streamer</h3>\n"
        "<video src=\"/stream.mp4\" autoplay muted playsinline controls width=\"640\"></video>\n"
        "<p>If nothing shows here, use a player: <code>ffplay -fflags nobuffer http://THIS-ADDRESS:8080/stream.mp4</code></p>\n"
        "<p><a href=\"/stats\">stats</a></p>\n";
    (void)arg;
    http_reply(req, 200, "text/html", page, sizeof(page) - 1);
}

static void page_stats(http_req_t *req, void *arg)
{
    char text[400];
    video_stats_t st = { 0 };
    frame_info_t info = { 0 };
    diag_heap_t heap;
    (void)arg;

    if (s_video != NULL) {
        video_pipeline_get_stats(s_video, &st);
        video_pipeline_get_info(s_video, &info);
    }
    diag_get_heap(&heap);
    snprintf(text, sizeof(text),
             "source=%s\nwidth=%u\nheight=%u\nfps=%u\nviewers=%d\n"
             "pictures=%u\nkey_pictures=%u\nbytes=%u\nlast_picture_bytes=%u\n"
             "parts_sent=%u\nparts_skipped=%u\nparts_held=%u\nsource_failures=%u\n"
             "heap_free=%u\nheap_lowest=%u\nheap_largest_block=%u\nuptime_ms=%u\n",
             s_source, info.width, info.height, info.fps, stream_http_viewers(),
             (unsigned)st.pictures, (unsigned)st.key_pictures, (unsigned)st.bytes, (unsigned)st.last_bytes,
             (unsigned)st.parts_sent, (unsigned)st.parts_skipped, (unsigned)st.parts_held,
             (unsigned)st.source_failures,
             (unsigned)heap.free, (unsigned)heap.lowest, (unsigned)heap.largest_block,
             (unsigned)osal_time_ms());
    http_reply_text(req, 200, text);
}

static const http_route_t routes[] = {
    { "GET", "/", page_index, NULL },
    { "GET", "/stream.mp4", stream_http_handler, NULL },
    { "GET", "/stats", page_stats, NULL },
};

/* ---- Start-up ---------------------------------------------------------- */

void app_main(void)
{
    net_wifi_info_t wifi;

    if (!storage_mount()) {
        printf("storage: cannot use the flash partition\n");
        return;
    }
    net_provision_serial(3000);         /* the setup prompt: Wi-Fi and settings over serial */

    if (!net_wifi_connect(30000)) {
        printf("wifi: %s\n", net_wifi_last_error());
        printf("Store the network name and password first: ./run.sh camera_streamer wifi-set\n");
        return;
    }
    net_wifi_get_info(&wifi);

    if (stream_http_sink() == NULL) {
        printf("video: out of memory\n");
        return;
    }
    const http_server_config_t server = {
        .routes = routes,
        .route_count = sizeof(routes) / sizeof(routes[0]),
        .port = PORT,
        .max_connections = 4,
        .timeout_ms = 3000,             /* a viewer that takes nothing for this long is dropped */
    };
    if (http_server_start(&server) == NULL) {
        printf("server: %s\n", net_last_error());
        return;
    }
    if (!osal_task_create("video", video_task, NULL, VIDEO_STACK, VIDEO_PRIORITY, VIDEO_CORE)) {
        printf("video: cannot start the task\n");
        return;
    }
    printf("STREAM READY http://%s:%d/stream.mp4\n", wifi.ip, PORT);

    for (;;) {
        osal_sleep_ms(10000);
        diag_print();
    }
}

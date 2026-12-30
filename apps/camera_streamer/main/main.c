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
 *     camera                 an Arducam Mini 2MP Plus, through the same pipeline
 *     camera-mjpeg           the same camera, but it makes JPEG pictures itself:
 *                            no pipeline, and the stream is /stream.mjpeg,
 *                            which a browser shows (see mjpeg.h)
 *
 * The camera's pins are the CAM_PIN_ lines below.
 *
 * Other settings: video.size (default 160x120; 640x480 for camera-mjpeg)
 * and video.fps (5; 10 for camera-mjpeg) for the test pattern and the
 * camera, video.skip (1: send only what changed between key pictures),
 * video.threshold (0: any change counts; 3 for the camera, whose noise
 * changes every picture a little).
 *
 * The pipeline does not know which source or which output it has: see
 * frame_src.h and video_sink.h. To send the stream somewhere
 * else, give the pipeline another sink.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "arducam.h"
#include "diag.h"
#include "frame_src.h"
#include "mjpeg.h"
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

/* The Arducam Mini 2MP Plus on a DevKit V1, in the order of its header:
 * CS, MOSI, MISO, SCK, GND, VCC (3V3), SDA, SCL. */
#define CAM_PIN_CS      5
#define CAM_PIN_MOSI    23
#define CAM_PIN_MISO    19
#define CAM_PIN_SCK     18
#define CAM_PIN_SDA     21
#define CAM_PIN_SCL     22
/* The fastest clocks that examples/14_camera_probe found free of errors. */
#define CAM_SPI_HZ      ARDUCAM_SPI_MAX_HZ
#define CAM_I2C_HZ      400000

static video_pipeline_t *s_video;       /* set once by the video task */
static const char *s_source = "none";
static bool s_mjpeg;                    /* video.src is camera-mjpeg: no pipeline */
static int s_width, s_height, s_fps;    /* of the MJPEG stream */

/* ---- The camera -------------------------------------------------------- */

/* The setting video.size, or the given size if it is not set. */
static void picture_size(int *width, int *height)
{
    char size[16] = "";
    if (storage_kv_get("video.size", size, sizeof(size))) {
        sscanf(size, "%dx%d", width, height);
    }
}

/* Open the camera and make sure that both of its chips answer. The task
 * that calls this is the one whose core serves the SPI interrupts. */
static arducam_t *open_camera(void)
{
    const arducam_config_t cfg = {
        .pin_cs = CAM_PIN_CS, .pin_mosi = CAM_PIN_MOSI, .pin_miso = CAM_PIN_MISO, .pin_sck = CAM_PIN_SCK,
        .pin_sda = CAM_PIN_SDA, .pin_scl = CAM_PIN_SCL,
        .spi_hz = CAM_SPI_HZ, .i2c_hz = CAM_I2C_HZ,
    };
    arducam_id_t id;
    arducam_t *cam = arducam_open(&cfg);
    if (cam == NULL || !arducam_reset(cam) || !arducam_check_chip(cam, 16) || !arducam_sensor_id(cam, &id)) {
        printf("camera: %s\n", arducam_last_error());
        printf("Check the wiring with: ./run.sh 14_camera_probe\n");
        arducam_close(cam);
        return NULL;
    }
    return cam;
}

/* ---- The video task ---------------------------------------------------- */

static frame_src_t *open_source(void)
{
    char src[96] = "";
    int width = 160, height = 120;

    storage_kv_get("video.src", src, sizeof(src));
    if (strncmp(src, "http://", 7) == 0) {
        return frame_src_http(src);
    }
    picture_size(&width, &height);
    if (strcmp(src, "camera") == 0) {
        arducam_t *cam = open_camera();
        if (cam == NULL) {
            frame_src_set_error("the camera does not answer");
            return NULL;
        }
        return frame_src_camera(cam, width, height, storage_kv_get_int("video.fps", 5));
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
        /* A camera's noise changes every part of every picture a little. */
        .threshold = (uint8_t)storage_kv_get_int("video.threshold", strcmp(src->name, "camera") == 0 ? 3 : 0),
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

/* ---- Web pages with video.src = camera-mjpeg --------------------------- */

static void page_index_mjpeg(http_req_t *req, void *arg)
{
    static const char page[] =
        "<!doctype html><title>camera_streamer</title>\n"
        "<h3>camera_streamer</h3>\n"
        "<img src=\"/stream.mjpeg\" width=\"640\" alt=\"the camera's stream\">\n"
        "<p><a href=\"/snapshot.jpg\">one picture</a> | <a href=\"/stats\">stats</a></p>\n";
    (void)arg;
    http_reply(req, 200, "text/html", page, sizeof(page) - 1);
}

static void page_stats_mjpeg(http_req_t *req, void *arg)
{
    char text[320];
    mjpeg_stats_t st;
    diag_heap_t heap;
    (void)arg;

    mjpeg_get_stats(&st);
    diag_get_heap(&heap);
    snprintf(text, sizeof(text),
             "source=%s\nwidth=%d\nheight=%d\nfps=%d\nviewers=%d\n"
             "pictures=%u\nbytes=%u\nlast_picture_bytes=%u\nsource_failures=%u\n"
             "heap_free=%u\nheap_lowest=%u\nheap_largest_block=%u\nuptime_ms=%u\n",
             s_source, s_width, s_height, s_fps, st.viewers,
             (unsigned)st.pictures, (unsigned)st.bytes, (unsigned)st.last_bytes, (unsigned)st.failures,
             (unsigned)heap.free, (unsigned)heap.lowest, (unsigned)heap.largest_block,
             (unsigned)osal_time_ms());
    http_reply_text(req, 200, text);
}

static const http_route_t routes_mjpeg[] = {
    { "GET", "/", page_index_mjpeg, NULL },
    { "GET", "/stream.mjpeg", mjpeg_stream_handler, NULL },
    { "GET", "/snapshot.jpg", mjpeg_snapshot_handler, NULL },
    { "GET", "/stats", page_stats_mjpeg, NULL },
};

/* The camera makes the pictures; all that is left to do here is to set it up. */
static bool start_mjpeg(void)
{
    arducam_t *cam = open_camera();
    s_width = 640;
    s_height = 480;
    picture_size(&s_width, &s_height);
    s_fps = storage_kv_get_int("video.fps", 10);
    if (cam == NULL) {
        return false;
    }
    if (!mjpeg_start(cam, s_width, s_height, s_fps)) {
        printf("camera: %s\n", arducam_last_error());
        arducam_close(cam);
        return false;
    }
    s_source = "camera-mjpeg";
    printf("video: camera, JPEG, %d x %d, at most %d pictures a second\n", s_width, s_height, s_fps);
    return true;
}

/* ---- Start-up ---------------------------------------------------------- */

void app_main(void)
{
    net_wifi_info_t wifi;
    char src[96] = "";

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

    storage_kv_get("video.src", src, sizeof(src));
    s_mjpeg = strcmp(src, "camera-mjpeg") == 0;
    if (s_mjpeg ? !start_mjpeg() : stream_http_sink() == NULL) {
        printf("video: cannot start\n");
        return;
    }
    const http_server_config_t server = {
        .routes = s_mjpeg ? routes_mjpeg : routes,
        .route_count = s_mjpeg ? (int)(sizeof(routes_mjpeg) / sizeof(routes_mjpeg[0]))
                               : (int)(sizeof(routes) / sizeof(routes[0])),
        .port = PORT,
        .max_connections = 4,
        .timeout_ms = 3000,             /* a viewer that takes nothing for this long is dropped */
    };
    if (http_server_start(&server) == NULL) {
        printf("server: %s\n", net_last_error());
        return;
    }
    if (!s_mjpeg && !osal_task_create("video", video_task, NULL, VIDEO_STACK, VIDEO_PRIORITY, VIDEO_CORE)) {
        printf("video: cannot start the task\n");
        return;
    }
    printf("STREAM READY http://%s:%d/stream.%s\n", wifi.ip, PORT, s_mjpeg ? "mjpeg" : "mp4");

    for (;;) {
        osal_sleep_ms(10000);
        diag_print();
    }
}

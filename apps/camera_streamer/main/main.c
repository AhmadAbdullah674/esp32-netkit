/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/*
 * camera_streamer - live video from this device, playable as it is made.
 *
 *     frames  ->  H.264, compressed or not  ->  fragmented MP4  ->  HTTP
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
 *                            which a browser shows (see cam_http.h)
 *     camera-raw             the camera's pictures as they are, not compressed
 *                            and not packed into anything: YUYV bytes at
 *                            /stream.yuv and /frame.yuv (see cam_http.h)
 *
 * The camera's pins are the CAM_PIN_ lines below.
 *
 * The camera's own settings (cam.slow, cam.mains, cam.tnr and the others)
 * are in the README.
 *
 * Other settings: video.size (default 160x120; 640x480 for camera-mjpeg)
 * and video.fps (5; 10 for camera-mjpeg) for the test pattern and the
 * camera, video.skip (1: send only what changed between key pictures),
 * video.threshold (0: any change counts; 3 for the camera, whose noise
 * changes every picture a little).
 *
 * How the pipeline writes its pictures is the setting video.codec:
 *
 *     (not set), h264        compressed (components/h264e). video.qp sets
 *                            how coarsely, 10 to 51 (not set: the
 *                            encoder's own value), and video.kbps a rate
 *                            to aim for (not set: none). Checked on a
 *                            computer against ffmpeg; not yet run on a
 *                            board.
 *     plain                  every sample as it is (components/h264_ipcm),
 *                            as before there was an encoder
 *
 * The pipeline does not know which source or which output it has: see
 * frame_src.h and video_sink.h. To send the stream somewhere
 * else, give the pipeline another sink.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "arducam.h"
#include "cam_http.h"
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
/* What video.src asks for. */
typedef enum {
    MODE_PIPELINE,      /* frames through the pipeline: /stream.mp4 */
    MODE_MJPEG,         /* camera-mjpeg: the camera's JPEGs, no pipeline */
    MODE_RAW,           /* camera-raw: the camera's YUYV pictures, no pipeline */
} run_mode_t;

static run_mode_t s_mode;
static int s_width, s_height, s_fps;    /* of the camera's pictures without the pipeline */
static char s_raw_page[1100];           /* the page at / for camera-raw */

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
 * that calls this is the one whose core serves the SPI interrupts.
 * yuyv: the pictures will be uncompressed, which decides the defaults. */
static arducam_t *open_camera(bool yuyv)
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
    /* Limits for the sensor's exposure, gain and white balance.
     * Uncompressed pictures halve the sensor's clock by default, because
     * the sensor makes far more of them than Wi-Fi carries, and at half
     * the clock 1 row a picture had a colour tint in place of 13
     * (160 x 120, room light, Wi-Fi off). They also get an exposure of
     * whole flickers of 60 Hz lamps and the noise filter. JPEG starts
     * with the driver's limits for JPEG: half the clock too, the same
     * flickers, and the board sets the exposure (arducam.h). */
    static const arducam_tune_t JPEG = ARDUCAM_TUNE_JPEG_DEFAULT;
    static const char *const WB[] = { "auto", "sunny", "cloudy", "office", "home", "sensor", "hold" };
    char wb[8] = "auto";
    arducam_tune_t tune = {
        .ae_level = (int8_t)storage_kv_get_int("cam.ae", 0),
        .gain_max = (uint8_t)storage_kv_get_int("cam.gain", 8),
        .slow = (uint8_t)storage_kv_get_int("cam.slow", yuyv ? 2 : JPEG.slow),
        .awb = ARDUCAM_AWB_AUTO,
        .warm = (uint8_t)storage_kv_get_int("cam.warm", 0),
        .mains = (uint8_t)storage_kv_get_int("cam.mains", yuyv ? 60 : JPEG.mains),
        .ae = (uint8_t)storage_kv_get_int("cam.expo", yuyv ? 0 : JPEG.ae),
        .denoise = (uint8_t)storage_kv_get_int("cam.tnr", yuyv ? 1 : 0),
        .line_hz = (uint16_t)storage_kv_get_int("cam.linehz", 0),
    };
    storage_kv_get("cam.wb", wb, sizeof(wb));
    for (int i = 0; i < (int)(sizeof(WB) / sizeof(WB[0])); i++) {
        if (strcmp(wb, WB[i]) == 0) {
            tune.awb = (uint8_t)i;
        }
    }
    if (!arducam_set_tune(cam, &tune)) {
        printf("camera: a cam. setting is not usable, the sensor's defaults stay: %s\n", arducam_last_error());
    } else {
        printf("camera: brightness %d, gain up to %d, clock slowed %d times, white balance %s, warm %d\n",
               tune.ae_level, tune.gain_max, tune.slow, WB[tune.awb], tune.warm);
        printf("camera: mains %d Hz, exposure set by the %s, noise filter %s\n",
               tune.mains, tune.ae == ARDUCAM_AE_FLICKERS ? "board" : "sensor", tune.denoise ? "on" : "off");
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
        arducam_t *cam = open_camera(true);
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

    /* video.codec: compressed unless "plain" is asked for. */
    char codec[8] = "h264";
    storage_kv_get("video.codec", codec, sizeof(codec));
    if (strcmp(codec, "h264") != 0 && strcmp(codec, "plain") != 0) {
        printf("video: video.codec is \"%s\", which is neither h264 nor plain; using h264\n", codec);
        strcpy(codec, "h264");
    }
    const bool compressed = strcmp(codec, "h264") == 0;
    const int qp = storage_kv_get_int("video.qp", 0);
    const int kbps = storage_kv_get_int("video.kbps", 0);
    int fps = storage_kv_get_int("video.fps", 5);       /* for video.kbps, until the source has said its own */

    video_config_t cfg = {
        .src = src,
        .sink = stream_http_sink(),
        .skip = storage_kv_get_int("video.skip", 1) != 0,
        /* A camera's noise changes every part of every picture a little. */
        .threshold = (uint8_t)storage_kv_get_int("video.threshold", strcmp(src->name, "camera") == 0 ? 3 : 0),
        .codec = compressed ? VIDEO_CODEC_H264 : VIDEO_CODEC_PLAIN,
        .qp = (uint8_t)(qp < 0 || qp > 255 ? 255 : qp),         /* the pipeline says what it accepts */
    };
    frame_info_t info;
    for (;;) {
        /* video.kbps is a rate, and the encoder aims at a size for each picture. */
        cfg.picture_bytes = compressed && kbps > 0 && fps > 0 ? (uint32_t)kbps * 125u / (uint32_t)fps : 0;
        /* A source on the network may not be up yet: keep trying. */
        while ((video = video_pipeline_create(&cfg)) == NULL) {
            printf("video: cannot start (%s); trying again in 3 s\n", video_last_error());
            osal_sleep_ms(3000);
        }
        video_pipeline_get_info(video, &info);
        if (cfg.picture_bytes == 0 || info.fps == fps) {
            break;
        }
        /* The source makes another number of frames a second than video.fps
         * says (frames from a computer): aim at the size that goes with it. */
        fps = info.fps;
        video_pipeline_destroy(video);
    }
    printf("video: %s, %u x %u, %u frames a second\n", src->name, info.width, info.height, info.fps);
    if (compressed) {
        char qp_text[16] = "not set", rate_text[48] = "not set";
        if (qp != 0) {
            snprintf(qp_text, sizeof(qp_text), "%d", qp);
        }
        if (cfg.picture_bytes != 0) {
            snprintf(rate_text, sizeof(rate_text), "%d (%u bytes a picture)", kbps, (unsigned)cfg.picture_bytes);
        }
        printf("video: codec h264 (compressed), video.qp %s, video.kbps %s, %s\n", qp_text, rate_text,
               cfg.skip ? "only what changed between key pictures" : "every picture a key picture");
    } else {
        printf("video: codec plain (not compressed), %s, video.threshold %u\n",
               cfg.skip ? "only what changed between key pictures" : "every picture whole", cfg.threshold);
    }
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
    char text[448];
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
             "codec=%s\nqp=%u\n"
             "pictures=%u\nkey_pictures=%u\nbytes=%u\nlast_picture_bytes=%u\n"
             "parts_sent=%u\nparts_skipped=%u\nparts_held=%u\nsource_failures=%u\n"
             "heap_free=%u\nheap_lowest=%u\nheap_largest_block=%u\nuptime_ms=%u\n",
             s_source, info.width, info.height, info.fps, stream_http_viewers(),
             /* qp: of the last compressed picture; 0 before the first one and with the plain codec. */
             s_video == NULL ? "none" : st.codec == VIDEO_CODEC_H264 ? "h264" : "plain", (unsigned)st.last_qp,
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

/* ---- Web pages without the pipeline: camera-mjpeg and camera-raw ------- */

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

/* A browser cannot show YUYV. The page fetches one picture after another
 * and turns each pair of pixels (Y0 U Y1 V) into two RGB pixels itself. */
static void make_raw_page(void)
{
    snprintf(s_raw_page, sizeof(s_raw_page),
        "<!doctype html><title>camera_streamer</title>\n"
        "<h3>camera_streamer: %d x %d, YUYV, not compressed</h3>\n"
        "<canvas id=\"c\" width=\"%d\" height=\"%d\" style=\"width:640px;image-rendering:pixelated\"></canvas>\n"
        "<p id=\"t\"></p><p><a href=\"/frame.yuv\">one picture</a> | <a href=\"/stats\">stats</a></p>\n"
        "<script>\n"
        "const W=%d,H=%d,g=document.getElementById('c').getContext('2d'),m=g.createImageData(W,H);let n=0;\n"
        "async function f(){try{\n"
        "const b=new Uint8Array(await(await fetch('/frame.yuv',{cache:'no-store'})).arrayBuffer());\n"
        "if(b.length==W*H*2){const d=m.data;for(let i=0,o=0;i<b.length;i+=4){\n"
        "const u=b[i+1]-128,v=b[i+3]-128;for(let k=0;k<4;k+=2){const y=b[i+k];\n"
        "d[o++]=y+1.402*v;d[o++]=y-0.344*u-0.714*v;d[o++]=y+1.772*u;d[o++]=255;}}\n"
        "g.putImageData(m,0,0);document.getElementById('t').textContent=(++n)+' pictures, '+b.length+' bytes each';}\n"
        "}catch(e){}setTimeout(f,%d);}f();\n"
        "</script>\n",
        s_width, s_height, s_width, s_height, s_width, s_height, 1000 / s_fps);
}

static void page_index_raw(http_req_t *req, void *arg)
{
    (void)arg;
    http_reply(req, 200, "text/html", s_raw_page, strlen(s_raw_page));
}

static void page_stats_camera(http_req_t *req, void *arg)
{
    char text[400];
    cam_http_stats_t st;
    diag_heap_t heap;
    (void)arg;

    cam_http_get_stats(&st);
    diag_get_heap(&heap);
    snprintf(text, sizeof(text),
             "source=%s\nwidth=%d\nheight=%d\nfps=%d\nviewers=%d\n"
             "pictures=%u\nbytes=%u\nlast_picture_bytes=%u\nsource_failures=%u\n"
             "wait_ms=%u\nread_ms=%u\nsend_ms=%u\nahead=%d\n"
             "heap_free=%u\nheap_lowest=%u\nheap_largest_block=%u\nuptime_ms=%u\n",
             s_source, s_width, s_height, s_fps, st.viewers,
             (unsigned)st.pictures, (unsigned)st.bytes, (unsigned)st.last_bytes, (unsigned)st.failures,
             st.wait_ms, st.read_ms, st.send_ms, st.ahead,
             (unsigned)heap.free, (unsigned)heap.lowest, (unsigned)heap.largest_block,
             (unsigned)osal_time_ms());
    http_reply_text(req, 200, text);
}

static const http_route_t routes_mjpeg[] = {
    { "GET", "/", page_index_mjpeg, NULL },
    { "GET", "/stream.mjpeg", cam_http_stream_handler, NULL },
    { "GET", "/snapshot.jpg", cam_http_picture_handler, NULL },
    { "GET", "/cam", cam_http_tune_handler, NULL },
    { "GET", "/reg", cam_http_reg_handler, NULL },
    { "GET", "/stats", page_stats_camera, NULL },
};

static const http_route_t routes_raw[] = {
    { "GET", "/", page_index_raw, NULL },
    { "GET", "/stream.yuv", cam_http_stream_handler, NULL },
    { "GET", "/frame.yuv", cam_http_picture_handler, NULL },
    { "GET", "/cam", cam_http_tune_handler, NULL },
    { "GET", "/reg", cam_http_reg_handler, NULL },
    { "GET", "/stats", page_stats_camera, NULL },
};

/* The camera makes the pictures and cam_http carries them; all that is
 * left to do here is to set the camera up. JPEGs are small, so they can
 * be large pictures; a YUYV picture of 160 x 120 is 38 KB already. */
static bool start_camera_http(void)
{
    bool jpeg = s_mode == MODE_MJPEG;
    arducam_t *cam = open_camera(!jpeg);
    s_width = jpeg ? 640 : 160;
    s_height = jpeg ? 480 : 120;
    picture_size(&s_width, &s_height);
    s_fps = storage_kv_get_int("video.fps", jpeg ? 10 : 5);
    if (cam == NULL) {
        return false;
    }
    if (s_fps < 1 ||
        !cam_http_start(cam, jpeg ? ARDUCAM_FORMAT_JPEG : ARDUCAM_FORMAT_YUYV, s_width, s_height, s_fps)) {
        printf("camera: %s\n", s_fps < 1 ? "video.fps must be 1 or more" : arducam_last_error());
        arducam_close(cam);
        return false;
    }
    /* JPEG only, and only if wanted: find the white balance on small
     * uncompressed pictures first, because in JPEG the board sees no
     * pixels. The other modes balance the colours on every picture. */
    if (jpeg && storage_kv_get_int("cam.jpegwb", 1) != 0) {
        uint64_t t0 = osal_time_ms();
        bool found = arducam_calibrate_wb(cam, 8000);
        printf("camera: white balance for JPEG %s after %u ms%s%s\n", found ? "found" : "not found",
               (unsigned)(osal_time_ms() - t0), found ? "" : ": ", found ? "" : arducam_last_error());
    }
    /* /reg lets a viewer write any register of the sensor: only on request. */
    cam_http_lab(storage_kv_get_int("cam.lab", 0) != 0);
    cam_http_ahead(storage_kv_get_int("cam.ahead", 1) != 0);
    s_source = jpeg ? "camera-mjpeg" : "camera-raw";
    make_raw_page();
    printf("video: camera, %s, %d x %d, at most %d pictures a second\n",
           jpeg ? "JPEG" : "YUYV not compressed", s_width, s_height, s_fps);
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
    s_mode = strcmp(src, "camera-mjpeg") == 0 ? MODE_MJPEG
           : strcmp(src, "camera-raw") == 0 ? MODE_RAW : MODE_PIPELINE;
    if (s_mode == MODE_PIPELINE ? stream_http_sink() == NULL : !start_camera_http()) {
        printf("video: cannot start\n");
        return;
    }
    const http_server_config_t server = {
        .routes = s_mode == MODE_MJPEG ? routes_mjpeg : s_mode == MODE_RAW ? routes_raw : routes,
        .route_count = s_mode == MODE_MJPEG ? (int)(sizeof(routes_mjpeg) / sizeof(routes_mjpeg[0]))
                     : s_mode == MODE_RAW ? (int)(sizeof(routes_raw) / sizeof(routes_raw[0]))
                     : (int)(sizeof(routes) / sizeof(routes[0])),
        .port = PORT,
        .max_connections = 4,
        .timeout_ms = 3000,             /* a viewer that takes nothing for this long is dropped */
    };
    if (http_server_start(&server) == NULL) {
        printf("server: %s\n", net_last_error());
        return;
    }
    if (s_mode == MODE_PIPELINE && !osal_task_create("video", video_task, NULL, VIDEO_STACK, VIDEO_PRIORITY, VIDEO_CORE)) {
        printf("video: cannot start the task\n");
        return;
    }
    printf("STREAM READY http://%s:%d/stream.%s\n", wifi.ip, PORT,
           s_mode == MODE_MJPEG ? "mjpeg" : s_mode == MODE_RAW ? "yuv" : "mp4");

    for (;;) {
        osal_sleep_ms(10000);
        diag_print();
    }
}

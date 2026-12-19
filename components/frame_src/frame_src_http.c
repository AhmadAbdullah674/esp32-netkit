/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/*
 * frame_src_http: frames fetched from a computer on the network, which
 * stands in for the camera (tools/frame_server.py makes them with ffmpeg).
 *
 * The device asks for each frame when it is ready for one:
 *
 *     GET /info            ->  "width=160 height=120 fps=5 format=yuyv422"
 *     GET /frame?after=N   ->  the newest frame with a number above N, as
 *                              raw YUYV bytes, its number in the header
 *                              X-Frame. The server waits up to a second
 *                              for a new one; status 204 if none came.
 *
 * So a slow device gets fewer frames, never old ones. One connection is
 * kept open for all requests.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "frame_src.h"
#include "net_http.h"
#include "net_socket.h"
#include "osal.h"

#define TIMEOUT_MS  5000
#define TRIES       5       /* requests answered "no new frame" before giving up */

typedef struct {
    frame_src_t base;
    char url[96];
    http_client_t *client;
    frame_info_t info;
    uint32_t last;          /* number of the last frame received */
    size_t left;            /* bytes of the current frame not read yet */
} http_src_t;

static bool fail(const char *what)
{
    char text[96];
    snprintf(text, sizeof(text), "frame server: %s", what);
    frame_src_set_error(text);
    return false;
}

static bool http_open(frame_src_t *src, frame_info_t *info)
{
    http_src_t *s = (http_src_t *)src;
    char text[96];
    int width = 0, height = 0, fps = 0;
    http_response_t resp;

    if (s->client == NULL) {
        s->client = http_client_open(s->url, TIMEOUT_MS);
        if (s->client == NULL) {
            return fail(net_last_error());
        }
    }
    const http_request_t req = { .url = "/info" };
    if (!http_client_request(s->client, &req, &resp) ||
        http_client_read_all(s->client, text, sizeof(text)) < 0) {
        return fail(net_last_error());
    }
    if (resp.status != 200 || sscanf(text, "width=%d height=%d fps=%d", &width, &height, &fps) != 3 ||
        strstr(text, "format=yuyv422") == NULL || width < 16 || height < 16 || width > 4080 ||
        height > 4080 || fps < 1 || fps > 60) {
        return fail("it does not describe its frames as expected (GET /info)");
    }
    s->info.width = (uint16_t)width;
    s->info.height = (uint16_t)height;
    s->info.fps = (uint8_t)fps;
    s->last = 0;
    s->left = 0;
    *info = s->info;
    return true;
}

static bool http_begin(frame_src_t *src, uint32_t *time_ms)
{
    http_src_t *s = (http_src_t *)src;
    char path[40], value[16];
    http_response_t resp;

    if (s->client == NULL) {
        return fail("not open");
    }
    for (int i = 0; i < TRIES; i++) {
        snprintf(path, sizeof(path), "/frame?after=%u", (unsigned)s->last);
        const http_request_t req = { .url = path };
        if (!http_client_request(s->client, &req, &resp)) {
            return fail(net_last_error());
        }
        if (resp.status == 200) {
            if (resp.content_length != (long)s->info.width * s->info.height * 2) {
                return fail("the frame size changed; restart this device");
            }
            if (http_client_header(s->client, "X-Frame", value, sizeof(value))) {
                s->last = (uint32_t)strtoul(value, NULL, 10);
            }
            s->left = (size_t)resp.content_length;
            *time_ms = (uint32_t)osal_time_ms();
            return true;
        }
        if (resp.status != 204) {
            snprintf(path, sizeof(path), "it answered with status %d", resp.status);
            return fail(path);
        }
    }
    return fail("no new frame (is ffmpeg still running there?)");
}

static bool http_read(frame_src_t *src, uint8_t *buf, int lines)
{
    http_src_t *s = (http_src_t *)src;
    size_t want = (size_t)lines * s->info.width * 2;
    if (want > s->left) {
        return fail("more lines asked for than the frame has");
    }
    while (want > 0) {
        int n = http_client_read(s->client, buf, want);
        if (n <= 0) {
            s->left = 0;
            return fail(n == 0 ? "the frame ended early" : net_last_error());
        }
        buf += n;
        want -= (size_t)n;
        s->left -= (size_t)n;
    }
    return true;
}

/* Read past what is left of the frame, so that the connection is ready
 * for the next request. */
static void http_end(frame_src_t *src)
{
    http_src_t *s = (http_src_t *)src;
    uint8_t skip[128];
    while (s->left > 0) {
        int n = http_client_read(s->client, skip, s->left < sizeof(skip) ? s->left : sizeof(skip));
        if (n <= 0) {
            break;      /* the next request opens a new connection */
        }
        s->left -= (size_t)n;
    }
    s->left = 0;
}

static void http_close(frame_src_t *src)
{
    http_src_t *s = (http_src_t *)src;
    http_client_close(s->client);
    free(s);
}

frame_src_t *frame_src_http(const char *url)
{
    if (url == NULL || strncmp(url, "http://", 7) != 0 || strlen(url) >= sizeof(((http_src_t *)0)->url)) {
        frame_src_set_error("frame server: the address must look like http://192.168.1.20:8090");
        return NULL;
    }
    http_src_t *s = calloc(1, sizeof(*s));
    if (s == NULL) {
        frame_src_set_error("out of memory");
        return NULL;
    }
    snprintf(s->url, sizeof(s->url), "%s", url);
    s->base.name = "http";
    s->base.open = http_open;
    s->base.begin = http_begin;
    s->base.read = http_read;
    s->base.end = http_end;
    s->base.close = http_close;
    return &s->base;
}

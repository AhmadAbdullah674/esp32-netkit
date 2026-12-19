/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/* net_grpc: unary gRPC calls over net_http2.
 *
 * On the wire a gRPC call is an HTTP/2 POST to "/package.Service/Method".
 * The request body and the reply body are each: one byte (1 = compressed,
 * not used here), four bytes of length, then the protobuf message. The
 * result of the call comes in two headers after the reply body (trailers):
 * grpc-status, a number, and grpc-message, a text. */

#include "net_grpc.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include <pb_decode.h>
#include <pb_encode.h>

#include "net_socket.h"
#include "osal.h"

#ifdef PB_BUFFER_ONLY
#error "net_grpc decodes a reply as it arrives: build nanopb without PB_BUFFER_ONLY"
#endif

#define PREFIX_LEN  5
#define USER_AGENT  "grpc-c-esp32-netkit/1.0"

struct grpc_channel {
    http2_client_t *http;
    uint32_t timeout_ms;
    const grpc_metadata_t *metadata;
    size_t metadata_count;
    uint64_t deadline;      /* of the call in progress, on the osal_time_ms() clock */
    bool read_failed;       /* reading the reply failed, as opposed to: the reply ended */
};

/* ---- Small helpers ----------------------------------------------------- */

static void set_status(grpc_status_t *status, int code, const char *message)
{
    status->code = code;
    snprintf(status->message, sizeof(status->message), "%s", message);
}

/* The connection failed or was too slow; net_last_error() has the words. */
static void set_transport_status(const grpc_channel_t *ch, grpc_status_t *status)
{
    bool late = osal_time_ms() >= ch->deadline;
    set_status(status, late ? GRPC_DEADLINE_EXCEEDED : GRPC_UNAVAILABLE, net_last_error());
}

/* Next part of the reply body.
 * Returns the byte count, 0 at its end, -1 on failure (read_failed is set). */
static int read_some(grpc_channel_t *ch, void *buf, size_t cap)
{
    int n = -1;
    if (osal_time_ms() >= ch->deadline) {
        net_set_error("timed out");
    } else {
        n = http2_client_read(ch->http, buf, cap);
    }
    if (n < 0) {
        ch->read_failed = true;
    }
    return n;
}

/* Read len bytes. Returns how many came before the reply ended, or -1. */
static int read_fully(grpc_channel_t *ch, uint8_t *buf, size_t len)
{
    size_t got = 0;
    while (got < len) {
        int n = read_some(ch, buf + got, len - got);
        if (n < 0) {
            return -1;
        }
        if (n == 0) {
            break;
        }
        got += (size_t)n;
    }
    return (int)got;
}

/* Read to the end of the reply body.
 * Returns 1 if there were bytes left in it, 0 if not, -1 on failure. */
static int skip_rest(grpc_channel_t *ch)
{
    uint8_t scratch[64];
    int any = 0, n;
    while ((n = read_some(ch, scratch, sizeof(scratch))) > 0) {
        any = 1;
    }
    return (n < 0) ? -1 : any;
}

/* nanopb takes the reply message through this, a few bytes at a time. */
static bool read_message(pb_istream_t *stream, pb_byte_t *buf, size_t count)
{
    return read_fully(stream->state, buf, count) == (int)count;
}

static int hex_digit(char ch)
{
    if (ch >= '0' && ch <= '9') {
        return ch - '0';
    }
    ch |= 0x20;     /* to lower case */
    return (ch >= 'a' && ch <= 'f') ? ch - 'a' + 10 : -1;
}

/* "%41" back to "A": grpc-message arrives percent-encoded. */
static void percent_decode(char *text)
{
    char *out = text;
    for (const char *p = text; *p != '\0'; ) {
        int high = (p[0] == '%') ? hex_digit(p[1]) : -1;
        int low = (high >= 0) ? hex_digit(p[2]) : -1;
        if (low >= 0) {
            *out++ = (char)(high * 16 + low);
            p += 3;
        } else {
            *out++ = *p++;
        }
    }
    *out = '\0';
}

/* What a reply that is not gRPC means, by its HTTP status (from the gRPC
 * documents: a proxy or a web server answered instead of the service). */
static int code_for_http_status(int http_status)
{
    switch (http_status) {
    case 400: return GRPC_INTERNAL;
    case 401: return GRPC_UNAUTHENTICATED;
    case 403: return GRPC_PERMISSION_DENIED;
    case 404: return GRPC_UNIMPLEMENTED;
    case 429:
    case 502:
    case 503:
    case 504: return GRPC_UNAVAILABLE;
    default:  return GRPC_UNKNOWN;
    }
}

/* The number in the grpc-status trailer (or header, when the server sent
 * no body at all); -1 if there is none. */
static int server_status(grpc_channel_t *ch)
{
    char text[16];
    if (!http2_client_trailer(ch->http, "grpc-status", text, sizeof(text)) &&
        !http2_client_header(ch->http, "grpc-status", text, sizeof(text))) {
        return -1;
    }
    char *end;
    long code = strtol(text, &end, 10);
    if (end == text || *end != '\0' || code < 0) {
        return -1;
    }
    return (code <= GRPC_UNAUTHENTICATED) ? (int)code : GRPC_UNKNOWN;
}

/* The server's grpc-message, cut to fit. Not merged into the caller: the
 * buffer is large for a small stack and only needed at the very end. */
__attribute__((noinline))
static void set_server_status(grpc_channel_t *ch, grpc_status_t *status, int code)
{
    char text[HTTP2_TRAILER_SIZE];
    if (!http2_client_trailer(ch->http, "grpc-message", text, sizeof(text)) &&
        !http2_client_header(ch->http, "grpc-message", text, sizeof(text))) {
        text[0] = '\0';
    }
    percent_decode(text);
    set_status(status, code, text);
}

/* ---- The call ----------------------------------------------------------- */

static bool call(grpc_channel_t *ch, const char *method,
                 const pb_msgdesc_t *request_fields, const void *request,
                 const pb_msgdesc_t *reply_fields, void *reply, grpc_status_t *status)
{
    ch->deadline = osal_time_ms() + ch->timeout_ms;
    ch->read_failed = false;

    /* The request body, prefix and message, in one block. */
    size_t size;
    if (!pb_get_encoded_size(&size, request_fields, request)) {
        set_status(status, GRPC_INTERNAL, "the request message cannot be encoded");
        return false;
    }
    uint8_t *body = malloc(PREFIX_LEN + size);
    if (body == NULL) {
        set_status(status, GRPC_INTERNAL, "out of memory");
        return false;
    }
    body[0] = 0;
    body[1] = (uint8_t)(size >> 24);
    body[2] = (uint8_t)(size >> 16);
    body[3] = (uint8_t)(size >> 8);
    body[4] = (uint8_t)size;
    pb_ostream_t out = pb_ostream_from_buffer(body + PREFIX_LEN, size);
    if (!pb_encode(&out, request_fields, request)) {
        set_status(status, GRPC_INTERNAL, PB_GET_ERROR(&out));
        free(body);
        return false;
    }

    /* The deadline goes to the server too, in milliseconds ("m") or, when
     * that needs more than 8 digits, in seconds ("S"). */
    char timeout_text[12];
    if (ch->timeout_ms <= 99999999u) {
        snprintf(timeout_text, sizeof(timeout_text), "%um", (unsigned)ch->timeout_ms);
    } else {
        snprintf(timeout_text, sizeof(timeout_text), "%uS", (unsigned)(ch->timeout_ms / 1000));
    }
    http2_header_t headers[4 + GRPC_MAX_METADATA] = {
        { "te", "trailers" },
        { "grpc-timeout", timeout_text },
        { "content-type", "application/grpc" },
        { "user-agent", USER_AGENT },
    };
    size_t count = 4;
    for (size_t i = 0; i < ch->metadata_count; i++) {
        headers[count++] = ch->metadata[i];
    }

    http_response_t resp;
    bool answered = http2_client_exchange(ch->http, "POST", method, headers, count,
                                          body, PREFIX_LEN + size, &resp);
    free(body);
    if (!answered) {
        set_transport_status(ch, status);
        return false;
    }

    /* The reply body, if this is gRPC at all (a proxy or a web server may
     * have answered instead). */
    char type[64];
    bool is_grpc = resp.status == 200 &&
                   http2_client_header(ch->http, "content-type", type, sizeof(type)) &&
                   strncasecmp(type, "application/grpc", 16) == 0;
    bool got_message = false;
    char problem[80] = "";      /* what is wrong with the reply, if anything */
    if (is_grpc) {
        uint8_t prefix[PREFIX_LEN];
        int got = read_fully(ch, prefix, sizeof(prefix));
        if (got == PREFIX_LEN && prefix[0] != 0) {
            snprintf(problem, sizeof(problem), "the reply is compressed, which this client does not support");
        } else if (got == PREFIX_LEN) {
            pb_istream_t in = {
                .callback = read_message,
                .state = ch,
                .bytes_left = ((size_t)prefix[1] << 24) | ((size_t)prefix[2] << 16) |
                              ((size_t)prefix[3] << 8) | prefix[4],
            };
            got_message = pb_decode(&in, reply_fields, reply);
            if (!got_message) {
                snprintf(problem, sizeof(problem), "the reply message could not be decoded (%s)", PB_GET_ERROR(&in));
            }
        } else if (got > 0) {
            snprintf(problem, sizeof(problem), "the reply is cut short");
        }
        /* On to the end of the body: the trailers come after it. */
        if (!ch->read_failed && skip_rest(ch) > 0 && got_message) {
            snprintf(problem, sizeof(problem), "more than one reply message (not a unary call?)");
        }
        if (ch->read_failed) {
            set_transport_status(ch, status);
            return false;
        }
    }

    int code = server_status(ch);
    if (code > 0) {
        set_server_status(ch, status, code);
    } else if (code < 0 && !is_grpc) {
        snprintf(problem, sizeof(problem), "the server did not answer in gRPC (HTTP status %d)", resp.status);
        set_status(status, code_for_http_status(resp.status), problem);
    } else if (code < 0) {
        set_status(status, GRPC_UNKNOWN, "the server sent no grpc-status");
    } else if (problem[0] != '\0') {
        set_status(status, GRPC_INTERNAL, problem);
    } else if (!got_message) {
        set_status(status, GRPC_INTERNAL, "the server sent no reply message");
    } else {
        set_status(status, GRPC_OK, "");
    }
    return status->code == GRPC_OK;
}

bool grpc_call(grpc_channel_t *ch, const char *method,
               const pb_msgdesc_t *request_fields, const void *request,
               const pb_msgdesc_t *reply_fields, void *reply,
               grpc_status_t *status)
{
    grpc_status_t unused;
    if (status == NULL) {
        status = &unused;
    }
    if (ch == NULL || method == NULL || method[0] != '/' || request_fields == NULL || request == NULL ||
        reply_fields == NULL || reply == NULL) {
        set_status(status, GRPC_INTERNAL, "bad argument");
    } else if (call(ch, method, request_fields, request, reply_fields, reply, status)) {
        return true;
    }
    net_set_errorf("gRPC status %d: %s", status->code, status->message);
    return false;
}

/* ---- Channels ----------------------------------------------------------- */

grpc_channel_t *grpc_open(const char *url, uint32_t timeout_ms)
{
    grpc_channel_t *ch = calloc(1, sizeof(*ch));
    if (ch == NULL) {
        net_set_error("out of memory");
        return NULL;
    }
    ch->timeout_ms = timeout_ms;
    ch->http = http2_client_open(url, timeout_ms);
    if (ch->http == NULL) {
        free(ch);
        return NULL;
    }
    return ch;
}

bool grpc_set_metadata(grpc_channel_t *ch, const grpc_metadata_t *metadata, size_t count)
{
    if (ch == NULL || count > GRPC_MAX_METADATA || (metadata == NULL && count > 0)) {
        net_set_error("bad argument");
        return false;
    }
    ch->metadata = metadata;
    ch->metadata_count = count;
    return true;
}

void grpc_close(grpc_channel_t *ch)
{
    if (ch != NULL) {
        http2_client_close(ch->http);
        free(ch);
    }
}

const char *grpc_status_name(int code)
{
    static const char *const names[] = {
        "OK", "CANCELLED", "UNKNOWN", "INVALID_ARGUMENT", "DEADLINE_EXCEEDED", "NOT_FOUND",
        "ALREADY_EXISTS", "PERMISSION_DENIED", "RESOURCE_EXHAUSTED", "FAILED_PRECONDITION", "ABORTED",
        "OUT_OF_RANGE", "UNIMPLEMENTED", "INTERNAL", "UNAVAILABLE", "DATA_LOSS", "UNAUTHENTICATED",
    };
    return (code >= 0 && code < (int)(sizeof(names) / sizeof(names[0]))) ? names[code] : "?";
}

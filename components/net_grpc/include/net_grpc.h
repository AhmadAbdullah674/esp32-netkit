/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/*
 * net_grpc - small gRPC client: one request message, one reply message
 * ("unary" calls), over net_http2, with nanopb for the messages.
 *
 * The message types come from a .proto file, turned into C by nanopb at
 * build time (kit_proto() in the app's CMakeLists.txt, see tools/kit_proto.cmake):
 *
 *        // hello.proto:  service Greeter { rpc SayHello (HelloRequest) returns (HelloReply); }
 *        #include "hello.pb.h"
 *
 *        grpc_channel_t *ch = grpc_open("https://example.com:443", 10000);
 *        helloworld_HelloRequest request = { .name = "esp32" };
 *        helloworld_HelloReply reply;
 *        grpc_status_t status;
 *        if (grpc_call(ch, "/helloworld.Greeter/SayHello",
 *                      helloworld_HelloRequest_fields, &request,
 *                      helloworld_HelloReply_fields, &reply, &status)) {
 *            printf("%s\n", reply.message);
 *        } else {
 *            printf("failed: %s: %s\n", grpc_status_name(status.code), status.message);
 *        }
 *        grpc_close(ch);
 *
 * Which URL means what:
 *   https://host:port  TLS (needs what net_tls.h needs: root certificate, clock)
 *   http://host:port   no TLS, as servers inside a private network often run
 *
 * Kept out on purpose, to stay small: streaming calls (more than one
 * message either way), compressed messages, retries, keep-alive pings,
 * load balancing. A channel carries one call at a time and may be used by
 * one task at a time. The request is encoded into one block of heap for
 * the time of the call; the reply is decoded as it arrives, with no copy
 * of the whole message.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <pb.h>

#include "net_http2.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The result codes of gRPC. Servers choose them; this client itself uses
 * DEADLINE_EXCEEDED (no reply in time), UNAVAILABLE (no connection, or it
 * broke), INTERNAL (the reply made no sense) and UNKNOWN / UNIMPLEMENTED
 * (the other side did not answer in gRPC at all). */
enum {
    GRPC_OK = 0,
    GRPC_CANCELLED = 1,
    GRPC_UNKNOWN = 2,
    GRPC_INVALID_ARGUMENT = 3,
    GRPC_DEADLINE_EXCEEDED = 4,
    GRPC_NOT_FOUND = 5,
    GRPC_ALREADY_EXISTS = 6,
    GRPC_PERMISSION_DENIED = 7,
    GRPC_RESOURCE_EXHAUSTED = 8,
    GRPC_FAILED_PRECONDITION = 9,
    GRPC_ABORTED = 10,
    GRPC_OUT_OF_RANGE = 11,
    GRPC_UNIMPLEMENTED = 12,
    GRPC_INTERNAL = 13,
    GRPC_UNAVAILABLE = 14,
    GRPC_DATA_LOSS = 15,
    GRPC_UNAUTHENTICATED = 16,
};

typedef struct {
    int code;               /* GRPC_OK or one of the codes above */
    char message[128];      /* the server's explanation, or this client's; cut if longer */
} grpc_status_t;

typedef struct grpc_channel grpc_channel_t;

/* A header sent with every call ("metadata"), e.g. { "authorization", "Bearer ..." }. */
typedef http2_header_t grpc_metadata_t;

/* Connect to the server. timeout_ms is the time each call may take (sent
 * to the server as the call's deadline) and applies to connecting too.
 * NULL on failure, see net_last_error(). */
grpc_channel_t *grpc_open(const char *url, uint32_t timeout_ms);

/* Send these headers with every call from now on. The array and its texts
 * are not copied: they must stay valid while the channel is used. Names in
 * lower case. At most GRPC_MAX_METADATA entries; count 0 for none. */
#define GRPC_MAX_METADATA  8
bool grpc_set_metadata(grpc_channel_t *ch, const grpc_metadata_t *metadata, size_t count);

/*
 * One call. method is "/package.Service/Method". The request and reply are
 * nanopb structures with their field descriptions (<Type>_fields from the
 * generated header).
 *
 * True if the server answered with status OK: reply is then filled in.
 * Otherwise reply holds nothing useful, and status (may be NULL) and
 * net_last_error() say what happened. If the connection was closed
 * meanwhile, it is opened again first.
 */
bool grpc_call(grpc_channel_t *ch, const char *method,
               const pb_msgdesc_t *request_fields, const void *request,
               const pb_msgdesc_t *reply_fields, void *reply,
               grpc_status_t *status);

/* "OK", "NOT_FOUND", ... for a status code; "?" for a number that is none. */
const char *grpc_status_name(int code);

/* NULL is ignored. */
void grpc_close(grpc_channel_t *ch);

#ifdef __cplusplus
}
#endif

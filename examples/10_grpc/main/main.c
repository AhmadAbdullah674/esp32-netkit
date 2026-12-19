/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/*
 * 10_grpc - call a gRPC service on your computer.
 *
 * Every 5 seconds: send a HelloRequest with a name, get a HelloReply with
 * a greeting. The two messages and the service are described in
 * main/hello.proto; the build turns that file into hello.pb.h (the C
 * structures helloworld_HelloRequest and helloworld_HelloReply).
 * If the server goes away, the next call connects again.
 *
 * The server address is the setting "echo.host" (and "grpc.port", 7788 if
 * not set). Store it with:   ./run.sh 10_grpc set-host
 * Run the server with:       ./run.sh 10_grpc grpc-server
 */
#include <stdio.h>
#include <string.h>

#include "diag.h"
#include "hello.pb.h"
#include "net_grpc.h"
#include "net_provision.h"
#include "net_socket.h"
#include "net_time.h"
#include "net_tls.h"
#include "net_wifi.h"
#include "osal.h"
#include "storage.h"

/* The kit's test root certificate (certs/root_ca.pem), built into the app.
 * The test server's certificate is signed by it. */
extern const char root_ca_pem[] asm("_binary_root_ca_pem_start");

/* One call of the method SayHello. */
static void say_hello(grpc_channel_t *ch, uint32_t seq)
{
    helloworld_HelloRequest request = helloworld_HelloRequest_init_zero;
    helloworld_HelloReply reply;
    grpc_status_t status;
    snprintf(request.name, sizeof(request.name), "esp32 #%u", (unsigned)seq);

    uint64_t start = osal_time_ms();
    if (grpc_call(ch, "/helloworld.Greeter/SayHello",
                  helloworld_HelloRequest_fields, &request,
                  helloworld_HelloReply_fields, &reply, &status)) {
        printf("SayHello(\"%s\"): \"%s\", greeting number %u, %u ms\n", request.name, reply.message,
               (unsigned)reply.count, (unsigned)(osal_time_ms() - start));
    } else {
        printf("SayHello failed: %s: %s\n", grpc_status_name(status.code), status.message);
    }
}

void app_main(void)
{
    char host[64], url[96];

    if (!storage_mount()) {
        printf("storage: mount failed\n");
        return;
    }
    net_provision_serial(3000);
    if (!storage_kv_get("echo.host", host, sizeof(host))) {
        printf("No server address stored. Run: ./run.sh 10_grpc set-host\n");
        return;
    }
    snprintf(url, sizeof(url), "https://%s:%d", host, (int)storage_kv_get_int("grpc.port", 7788));

    if (!net_wifi_connect(30000)) {
        printf("Wi-Fi: %s\n", net_wifi_last_error());
        return;
    }
    /* TLS checks the server's certificate: against a root certificate, and
     * against today's date, so the clock must be set. */
    if (!net_tls_set_ca_pem(root_ca_pem)) {
        printf("Root certificate: %s\n", net_last_error());
        return;
    }
    if (!net_time_sync(15000)) {
        printf("No time from the internet (" NET_TIME_DEFAULT_SERVER ")\n");
        return;
    }

    /* A channel is the connection to the server; each call may take 5 s. */
    grpc_channel_t *ch = NULL;
    for (uint32_t seq = 1;; seq++) {
        if (ch == NULL && (ch = grpc_open(url, 5000)) != NULL) {
            printf("gRPC channel to %s open\n", url);
        }
        if (ch != NULL) {
            say_hello(ch, seq);
        } else {
            printf("Cannot connect to %s: %s. Is the server running? Trying again in 5 s\n", url, net_last_error());
        }
        if (seq % 10 == 0) {
            diag_print();
        }
        osal_sleep_ms(5000);
    }
}

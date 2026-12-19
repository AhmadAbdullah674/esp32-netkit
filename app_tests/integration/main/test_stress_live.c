/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/* Many TLS connections at once: three HTTPS and three WSS connections to
 * the computer, each used by a task of its own, all sending and receiving
 * for RUN_SECONDS. Every byte that comes back is compared.
 *
 * One HTTPS connection is closed and opened again all the time, so that
 * TLS handshakes happen under full load, when memory is shortest. An attempt
 * that fails for want of memory is repeated, as an app would do. What must
 * hold is that no data is lost or mixed up, that no other connection is
 * lost or stalls, and that all six work once the load is gone.
 *
 * The second test is the same with the three WebSockets on one connection
 * (net_ws_h2).
 *
 * These tests run with the settings in tools/sdkconfig.many_tls:
 *     ./run.sh integration stress
 * With the default settings six TLS connections hold 150 KB of heap. What is
 * left is too little for the traffic of all six: the heap runs empty, and
 * connections stall for many seconds or are lost. Wi-Fi is already
 * connected. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "diag.h"
#include "live.h"
#include "net_http.h"
#include "net_socket.h"
#include "net_tls.h"
#include "net_ws.h"
#include "net_ws_h2.h"
#include "osal.h"
#include "sdkconfig.h"
#include "unity.h"

enum {
    HTTPS_COUNT = 3,
    WSS_COUNT = 3,
    WORKERS = HTTPS_COUNT + WSS_COUNT,
    RUN_SECONDS = 20,
    BUFFER = 1024,
    REOPEN_EVERY = 10,          /* requests between two handshakes of the first HTTPS worker */
    TIMEOUT_MS = 15000,
    STALL_MS = 8000,            /* one exchange must not take longer (measured: up to 2.3 s) */
    STACK = 4096,
    STACK_HANDSHAKE = 6144,
};

/* Message sizes, used in turn: small ones, around a frame's and a buffer's
 * limit, and larger than any buffer on the board. */
static const size_t SIZES[] = { 1, 125, 126, 1000, 1024, 4000, 10000 };
enum { SIZE_COUNT = sizeof(SIZES) / sizeof(SIZES[0]) };

/* What the workers share. */
typedef struct {
    osal_mutex_t gate;          /* the test holds it until every worker exists */
    osal_queue_t done;          /* one item from each worker that has ended */
    uint64_t until;
} run_t;

typedef struct {
    int number;
    run_t *run;
    http_client_t *http;        /* one of the two */
    ws_t *ws;

    unsigned exchanges;         /* messages or requests that came back unchanged */
    unsigned since_open;        /* requests since the HTTPS connection was opened */
    unsigned bytes;             /* each way */
    unsigned slowest_ms;
    unsigned reopened;
    unsigned not_opened;        /* attempts that failed */
    unsigned slowest_open_ms;
    unsigned stack_free;
    bool ok;
    char why[128];
    uint8_t buf[BUFFER];
} worker_t;

/* Each exchange has data of its own, so that data of another connection or
 * of an earlier message is noticed. */
static uint8_t byte_at(const worker_t *w, size_t i)
{
    return live_pattern(i + (size_t)w->number * 1000 + w->exchanges * 13);
}

static size_t fill(worker_t *w, size_t from, size_t size)
{
    size_t n = size - from < BUFFER ? size - from : BUFFER;
    for (size_t i = 0; i < n; i++) {
        w->buf[i] = byte_at(w, from + i);
    }
    return n;
}

static bool same(const worker_t *w, size_t from, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (w->buf[i] != byte_at(w, from + i)) {
            return false;
        }
    }
    return true;
}

/* A worker runs in a task of its own, where Unity's assertions must not be
 * used: it notes what went wrong, and the test reads it afterwards. */
static bool fail(worker_t *w, const char *what, size_t size)
{
    snprintf(w->why, sizeof(w->why), "connection %d, exchange %u (%u bytes): %s",
             w->number, w->exchanges, (unsigned)size, what);
    return false;
}

static bool ws_exchange(worker_t *w, size_t size)
{
    bool ok = ws_send_begin(w->ws, WS_BINARY, size);
    for (size_t sent = 0; ok && sent < size;) {
        size_t n = fill(w, sent, size);
        ok = ws_send_part(w->ws, w->buf, n);
        sent += n;
    }
    if (!ok) {
        return fail(w, net_last_error(), size);
    }
    size_t got = 0;
    ws_msg_t msg = { 0 };
    while (!msg.final) {
        int n = ws_recv(w->ws, w->buf, BUFFER, &msg, TIMEOUT_MS);
        if (n < 0) {
            return fail(w, net_last_error(), size);
        }
        if (got + (size_t)n > size || !same(w, got, (size_t)n)) {
            return fail(w, "not what was sent", size);
        }
        got += (size_t)n;
    }
    return got == size || fail(w, "message cut short", size);
}

static bool http_exchange(worker_t *w, size_t size)
{
    const http_request_t req = { .method = "POST", .url = "/echo", .body_len = size };
    http_response_t resp = { 0 };
    bool ok = http_client_begin(w->http, &req);
    for (size_t sent = 0; ok && sent < size;) {
        size_t n = fill(w, sent, size);
        ok = http_client_write(w->http, w->buf, n);
        sent += n;
    }
    if (!ok || !http_client_finish(w->http, &resp)) {
        return fail(w, net_last_error(), size);
    }
    if (resp.status != 200) {
        return fail(w, "wrong status", size);
    }
    size_t got = 0;
    int n;
    while ((n = http_client_read(w->http, w->buf, BUFFER)) > 0) {
        if (got + (size_t)n > size || !same(w, got, (size_t)n)) {
            return fail(w, "not what was sent", size);
        }
        got += (size_t)n;
    }
    return n < 0 ? fail(w, net_last_error(), size)
                 : got == size || fail(w, "reply cut short", size);
}

static void note_time(unsigned *slowest, uint64_t start)
{
    unsigned ms = (unsigned)(osal_time_ms() - start);
    if (ms > *slowest) {
        *slowest = ms;
    }
}

/* One message or request there and back. */
static bool exchange(worker_t *w)
{
    size_t size = SIZES[(w->exchanges + (unsigned)w->number) % SIZE_COUNT];
    uint64_t start = osal_time_ms();
    if (!(w->ws != NULL ? ws_exchange(w, size) : http_exchange(w, size))) {
        return false;
    }
    w->exchanges++;
    w->since_open++;
    w->bytes += size;
    note_time(&w->slowest_ms, start);
    return w->slowest_ms <= STALL_MS || fail(w, "that took too long", size);
}

/* http_client_begin() opens a connection again without a word if it was
 * lost. The server counts the requests on each connection, so its count
 * shows whether that has happened. */
static bool never_lost(worker_t *w)
{
    const http_request_t req = { .url = "/count" };
    http_response_t resp;
    char count[16], want[16];
    if (!http_client_request(w->http, &req, &resp) ||
        http_client_read_all(w->http, count, sizeof(count)) < 0) {
        return fail(w, net_last_error(), 0);
    }
    snprintf(want, sizeof(want), "%u", w->since_open + 1);
    return strcmp(count, want) == 0 || fail(w, "the connection was lost and opened again", 0);
}

static http_client_t *open_https(void)
{
    char url[96];
    live_url(url, sizeof(url), "https", LIVE_HTTPS, "");
    return http_client_open(url, TIMEOUT_MS);
}

/* Open the closed connection of the first worker again, if there is memory. */
static void try_to_open(worker_t *w)
{
    uint64_t start = osal_time_ms();
    w->http = open_https();
    if (w->http != NULL) {
        w->reopened++;
        w->since_open = 0;
        note_time(&w->slowest_open_ms, start);
    } else {
        w->not_opened++;
        fail(w, net_last_error(), 0);
        w->ok = strcmp(net_last_error(), "out of memory") == 0;     /* for any other reason the test fails */
        osal_sleep_ms(100);
    }
}

static void worker(void *arg)
{
    worker_t *w = arg;
    osal_mutex_lock(w->run->gate, OSAL_WAIT_FOREVER);
    osal_mutex_unlock(w->run->gate);
    while (w->ok && osal_time_ms() < w->run->until) {
        if (w->http == NULL && w->ws == NULL) {
            try_to_open(w);
            continue;
        }
        w->ok = exchange(w);
        if (w->ok && w->number == 0 && w->exchanges % REOPEN_EVERY == 0) {
            w->ok = never_lost(w);
            http_client_close(w->http);
            w->http = NULL;
        }
    }
    w->stack_free = osal_task_stack_free(NULL);
    const uint8_t one = 1;
    osal_queue_send(w->run->done, &one, OSAL_WAIT_FOREVER);
}

static void heap_line(const char *when)
{
    diag_heap_t heap;
    diag_get_heap(&heap);
    printf("  %-34s heap free %6u, largest block %6u, lowest so far %6u\n", when,
           (unsigned)heap.free, (unsigned)heap.largest_block, (unsigned)heap.lowest);
}

/* Open the six connections, from the test's own task. */
static bool open_all(worker_t *workers, ws_h2_t **h2, bool shared, char *why, size_t cap)
{
    char url[96];
    bool ok = true;
    if (shared) {
        live_url(url, sizeof(url), "wss", LIVE_H2, "");
        *h2 = ws_h2_open(url, TIMEOUT_MS);
        ok = *h2 != NULL;
    }
    live_url(url, sizeof(url), "wss", LIVE_HTTPS, "/ws");
    for (int i = 0; ok && i < WORKERS; i++) {
        if (i < HTTPS_COUNT) {
            workers[i].http = open_https();
        } else {
            workers[i].ws = shared ? ws_h2_connect(*h2, "/ws", NULL) : ws_connect(url, NULL, TIMEOUT_MS);
        }
        ok = workers[i].http != NULL || workers[i].ws != NULL;
    }
    if (!ok) {
        snprintf(why, cap, "opening the connections: %s", net_last_error());
    }
    return ok;
}

/* Start a task for each connection, let them all begin at the same moment,
 * and wait until they have ended. */
static bool run_all(worker_t *workers, run_t *run, char *why, size_t cap)
{
    int started = 0;
    osal_mutex_lock(run->gate, OSAL_WAIT_FOREVER);
    while (started < WORKERS &&
           osal_task_create("stress", worker, &workers[started],
                            started < HTTPS_COUNT ? STACK_HANDSHAKE : STACK, 5, OSAL_CORE_ANY) != NULL) {
        started++;
    }
    run->until = (started == WORKERS) ? osal_time_ms() + RUN_SECONDS * 1000 : 0;
    osal_mutex_unlock(run->gate);
    for (int i = 0; i < started; i++) {
        uint8_t one;
        osal_queue_recv(run->done, &one, OSAL_WAIT_FOREVER);    /* every call of a worker has a timeout */
    }
    if (started < WORKERS) {
        snprintf(why, cap, "no memory for the task of connection %d", started);
    }
    return started == WORKERS;
}

static void report(const worker_t *workers, unsigned ms, int tls)
{
    unsigned total = 0;
    for (int i = 0; i < WORKERS; i++) {
        const worker_t *w = &workers[i];
        printf("  %s %d: %4u exchanges, %7u bytes each way, slowest %4u ms, stack free %u\n",
               w->ws != NULL ? "WSS  " : "HTTPS", i, w->exchanges, w->bytes, w->slowest_ms, w->stack_free);
        total += w->bytes;
    }
    printf("  HTTPS 0: opened %u times again (slowest %u ms), %u attempts failed%s%s\n",
           workers[0].reopened, workers[0].slowest_open_ms, workers[0].not_opened,
           workers[0].not_opened > 0 ? ", the last: " : "", workers[0].not_opened > 0 ? workers[0].why : "");
    printf("  %d TLS connections, %u s: %u bytes each way, %u kbit/s each way\n",
           tls, ms / 1000, total, (unsigned)((uint64_t)total * 8 / (ms > 0 ? ms : 1)));
}

static void stress(bool shared)
{
#if !CONFIG_MBEDTLS_DYNAMIC_BUFFER
    TEST_IGNORE_MESSAGE("needs tools/sdkconfig.many_tls; run ./run.sh integration stress");
#endif
    char why[160] = "out of memory";
    live_need_tls();
    heap_line("before:");

    worker_t *workers = calloc(WORKERS, sizeof(*workers));
    run_t run = { .gate = osal_mutex_create(), .done = osal_queue_create(WORKERS, 1) };
    ws_h2_t *h2 = NULL;
    int tls = 0;
    unsigned reopened = 0;
    bool ok = workers != NULL && run.gate != NULL && run.done != NULL;
    for (int i = 0; ok && i < WORKERS; i++) {
        workers[i].number = i;
        workers[i].run = &run;
        workers[i].ok = true;
    }
    ok = ok && open_all(workers, &h2, shared, why, sizeof(why));
    if (ok) {
        heap_line(shared ? "3 HTTPS, 1 connection with 3 WSS:" : "3 HTTPS and 3 WSS open:");
        tls = net_tls_open_count();
        uint64_t start = osal_time_ms();
        ok = run_all(workers, &run, why, sizeof(why));
        unsigned ms = (unsigned)(osal_time_ms() - start);
        heap_line("after the run:");
        report(workers, ms, tls);
    }
    /* The load is gone: every connection must work, and be the one that was
     * opened. */
    for (int i = 0; ok && i < WORKERS; i++) {
        worker_t *w = &workers[i];
        reopened += w->reopened;
        if (w->ok && w->http == NULL && w->ws == NULL) {
            try_to_open(w);
            w->ok = w->http != NULL;
        }
        ok = w->ok && exchange(w) && (w->http == NULL || never_lost(w));
        if (!ok) {
            snprintf(why, sizeof(why), "%s", w->why);
        }
    }

    for (int i = 0; workers != NULL && i < WORKERS; i++) {
        http_client_close(workers[i].http);
        ws_close(workers[i].ws);
    }
    ws_h2_close(h2);
    osal_queue_delete(run.done);
    osal_mutex_delete(run.gate);
    free(workers);

    TEST_ASSERT_TRUE_MESSAGE(ok, why);
    TEST_ASSERT_GREATER_THAN_MESSAGE(0, reopened, "no handshake took place under load");
    TEST_ASSERT_EQUAL(shared ? HTTPS_COUNT + 1 : WORKERS, tls);
    TEST_ASSERT_EQUAL(0, net_tls_open_count());
}

TEST_CASE("live: stress: 3 HTTPS and 3 WSS connections at once", "[live][stress]")
{
    stress(false);
}

TEST_CASE("live: stress: 3 HTTPS connections and 3 WebSockets on one connection", "[live][stress]")
{
    stress(true);
}

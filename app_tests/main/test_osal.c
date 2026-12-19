/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/* On-device tests for components/osal. */

#include "osal.h"
#include "unity.h"

/* ---- Tasks ------------------------------------------------------------ */

static void report_core_task(void *arg)
{
    int core = osal_core_id();
    osal_queue_send((osal_queue_t)arg, &core, OSAL_WAIT_FOREVER);
}

TEST_CASE("task runs on the core it was pinned to", "[osal]")
{
    osal_queue_t q = osal_queue_create(1, sizeof(int));
    TEST_ASSERT_NOT_NULL(q);

    for (int core = 0; core < osal_core_count(); core++) {
        int seen = -1;
        TEST_ASSERT_NOT_NULL(osal_task_create("pinned", report_core_task, q, 2048, 5, core));
        TEST_ASSERT_TRUE(osal_queue_recv(q, &seen, 1000));
        TEST_ASSERT_EQUAL_INT(core, seen);
    }

    osal_sleep_ms(50);   /* let the tasks end before their queue goes away */
    osal_queue_delete(q);
}

TEST_CASE("task with OSAL_CORE_ANY runs and may return", "[osal]")
{
    osal_queue_t q = osal_queue_create(1, sizeof(int));
    int seen = -1;

    TEST_ASSERT_NOT_NULL(osal_task_create("any", report_core_task, q, 2048, 5, OSAL_CORE_ANY));
    TEST_ASSERT_TRUE(osal_queue_recv(q, &seen, 1000));
    TEST_ASSERT_TRUE(seen >= 0 && seen < osal_core_count());

    osal_sleep_ms(50);
    osal_queue_delete(q);
}

TEST_CASE("task create rejects bad arguments", "[osal]")
{
    TEST_ASSERT_NULL(osal_task_create("bad", report_core_task, NULL, 2048, 5, osal_core_count()));
    TEST_ASSERT_NULL(osal_task_create("bad", report_core_task, NULL, 2048, 5, -2));
    TEST_ASSERT_NULL(osal_task_create("bad", report_core_task, NULL, 2048, -1, 0));
    TEST_ASSERT_NULL(osal_task_create("bad", NULL, NULL, 2048, 5, 0));
}

TEST_CASE("stack headroom of the calling task is reported", "[osal]")
{
    uint32_t free_bytes = osal_task_stack_free(NULL);
    TEST_ASSERT_GREATER_THAN_UINT32(0, free_bytes);
    TEST_ASSERT_LESS_THAN_UINT32(8192, free_bytes);   /* main task stack is 8192 */
}

/* ---- Time ------------------------------------------------------------- */

TEST_CASE("sleep and clock agree", "[osal]")
{
    uint64_t start = osal_time_ms();
    osal_sleep_ms(200);
    uint32_t elapsed = (uint32_t)(osal_time_ms() - start);
    TEST_ASSERT_UINT32_WITHIN(15, 200, elapsed);
}

/* ---- Queue ------------------------------------------------------------ */

#define ORDER_COUNT 1000

static void order_producer_task(void *arg)
{
    for (uint32_t i = 0; i < ORDER_COUNT; i++) {
        osal_queue_send((osal_queue_t)arg, &i, OSAL_WAIT_FOREVER);
    }
}

TEST_CASE("queue keeps order between two cores", "[osal]")
{
    osal_queue_t q = osal_queue_create(4, sizeof(uint32_t));
    TEST_ASSERT_NOT_NULL(q);

    /* The test itself runs on core 0; the producer goes on the last core. */
    TEST_ASSERT_NOT_NULL(osal_task_create("order", order_producer_task, q, 2048, 5,
                                          osal_core_count() - 1));
    for (uint32_t expected = 0; expected < ORDER_COUNT; expected++) {
        uint32_t got = UINT32_MAX;
        TEST_ASSERT_TRUE(osal_queue_recv(q, &got, 1000));
        TEST_ASSERT_EQUAL_UINT32(expected, got);
    }
    TEST_ASSERT_EQUAL_UINT32(0, osal_queue_count(q));

    osal_sleep_ms(50);
    osal_queue_delete(q);
}

TEST_CASE("queue receive times out when empty", "[osal]")
{
    osal_queue_t q = osal_queue_create(1, sizeof(int));
    int item;

    uint64_t start = osal_time_ms();
    TEST_ASSERT_FALSE(osal_queue_recv(q, &item, 100));
    TEST_ASSERT_UINT32_WITHIN(15, 100, (uint32_t)(osal_time_ms() - start));
    TEST_ASSERT_FALSE(osal_queue_recv(q, &item, OSAL_NO_WAIT));

    osal_queue_delete(q);
}

TEST_CASE("queue send fails when full", "[osal]")
{
    osal_queue_t q = osal_queue_create(2, sizeof(int));
    int item = 7;

    TEST_ASSERT_TRUE(osal_queue_send(q, &item, OSAL_NO_WAIT));
    TEST_ASSERT_TRUE(osal_queue_send(q, &item, OSAL_NO_WAIT));
    TEST_ASSERT_FALSE(osal_queue_send(q, &item, OSAL_NO_WAIT));
    TEST_ASSERT_EQUAL_UINT32(2, osal_queue_count(q));

    osal_queue_delete(q);
}

TEST_CASE("queue create rejects zero sizes", "[osal]")
{
    TEST_ASSERT_NULL(osal_queue_create(0, 4));
    TEST_ASSERT_NULL(osal_queue_create(4, 0));
}

/* ---- Mutex ------------------------------------------------------------ */

#define INCREMENTS_PER_TASK 20000

typedef struct {
    osal_mutex_t lock;
    osal_queue_t done;
    volatile uint32_t counter;
} counter_ctx_t;

static void counter_task(void *arg)
{
    counter_ctx_t *ctx = arg;
    for (int i = 0; i < INCREMENTS_PER_TASK; i++) {
        osal_mutex_lock(ctx->lock, OSAL_WAIT_FOREVER);
        ctx->counter = ctx->counter + 1;
        osal_mutex_unlock(ctx->lock);
    }
    int finished = 1;
    osal_queue_send(ctx->done, &finished, OSAL_WAIT_FOREVER);
}

TEST_CASE("mutex protects a counter shared by tasks on every core", "[osal]")
{
    static counter_ctx_t ctx;
    int cores = osal_core_count();
    ctx.counter = 0;
    ctx.lock = osal_mutex_create();
    ctx.done = osal_queue_create((uint32_t)cores, sizeof(int));
    TEST_ASSERT_NOT_NULL(ctx.lock);
    TEST_ASSERT_NOT_NULL(ctx.done);

    for (int core = 0; core < cores; core++) {
        TEST_ASSERT_NOT_NULL(osal_task_create("counter", counter_task, &ctx, 2048, 5, core));
    }
    for (int core = 0; core < cores; core++) {
        int finished;
        TEST_ASSERT_TRUE(osal_queue_recv(ctx.done, &finished, 10000));
    }
    TEST_ASSERT_EQUAL_UINT32((uint32_t)cores * INCREMENTS_PER_TASK, ctx.counter);

    osal_sleep_ms(50);
    osal_queue_delete(ctx.done);
    osal_mutex_delete(ctx.lock);
}

typedef struct {
    osal_mutex_t lock;
    osal_queue_t result;
} trylock_ctx_t;

static void trylock_task(void *arg)
{
    trylock_ctx_t *ctx = arg;
    int got_it = osal_mutex_lock(ctx->lock, 50) ? 1 : 0;
    if (got_it) {
        osal_mutex_unlock(ctx->lock);
    }
    osal_queue_send(ctx->result, &got_it, OSAL_WAIT_FOREVER);
}

TEST_CASE("mutex lock times out while another task holds it", "[osal]")
{
    static trylock_ctx_t ctx;
    int got_it = -1;
    ctx.lock = osal_mutex_create();
    ctx.result = osal_queue_create(1, sizeof(int));

    /* Held by the test: the helper must give up after its 50 ms timeout. */
    TEST_ASSERT_TRUE(osal_mutex_lock(ctx.lock, OSAL_NO_WAIT));
    TEST_ASSERT_NOT_NULL(osal_task_create("trylock", trylock_task, &ctx, 2048, 5, OSAL_CORE_ANY));
    TEST_ASSERT_TRUE(osal_queue_recv(ctx.result, &got_it, 1000));
    TEST_ASSERT_EQUAL_INT(0, got_it);

    /* Released: the helper must now get it. */
    osal_mutex_unlock(ctx.lock);
    TEST_ASSERT_NOT_NULL(osal_task_create("trylock", trylock_task, &ctx, 2048, 5, OSAL_CORE_ANY));
    TEST_ASSERT_TRUE(osal_queue_recv(ctx.result, &got_it, 1000));
    TEST_ASSERT_EQUAL_INT(1, got_it);

    osal_sleep_ms(50);
    osal_queue_delete(ctx.result);
    osal_mutex_delete(ctx.lock);
}

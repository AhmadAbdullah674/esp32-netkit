/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/*
 * 02_tasks - two tasks on different CPU cores talking through a queue.
 *
 *   producer (core 1) --queue--> consumer (core 0)
 *
 * Both also update one shared counter, protected by a mutex.
 * diag prints heap and per-task stack headroom every 5 seconds.
 */
#include <stdio.h>

#include "diag.h"
#include "osal.h"

typedef struct {
    uint32_t seq;
    int from_core;
} msg_t;

static osal_queue_t s_queue;
static osal_mutex_t s_lock;
static uint32_t s_shared_count;   /* guarded by s_lock */

static uint32_t bump_shared_count(void)
{
    osal_mutex_lock(s_lock, OSAL_WAIT_FOREVER);
    uint32_t value = ++s_shared_count;
    osal_mutex_unlock(s_lock);
    return value;
}

static void producer(void *arg)
{
    (void)arg;
    for (uint32_t seq = 0;; seq++) {
        msg_t msg = { .seq = seq, .from_core = osal_core_id() };
        osal_queue_send(s_queue, &msg, OSAL_WAIT_FOREVER);
        bump_shared_count();
        osal_sleep_ms(500);
    }
}

static void consumer(void *arg)
{
    (void)arg;
    msg_t msg;
    for (;;) {
        if (osal_queue_recv(s_queue, &msg, OSAL_WAIT_FOREVER)) {
            uint32_t count = bump_shared_count();
            printf("consumer on core %d got #%u from core %d (shared_count=%u)\n",
                   osal_core_id(), (unsigned)msg.seq, msg.from_core, (unsigned)count);
        }
    }
}

void app_main(void)
{
    s_queue = osal_queue_create(8, sizeof(msg_t));
    s_lock = osal_mutex_create();
    if (s_queue == NULL || s_lock == NULL) {
        printf("out of memory\n");
        return;
    }

    diag_start(5000);
    osal_task_create("consumer", consumer, NULL, 4096, 5, 0);
    osal_task_create("producer", producer, NULL, 4096, 5, 1);
}

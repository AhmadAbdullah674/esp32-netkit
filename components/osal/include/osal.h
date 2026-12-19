/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/*
 * osal - small OS abstraction layer.
 *
 * Apps and components call these functions instead of the RTOS directly,
 * so the RTOS underneath can be replaced by writing one new osal_<rtos>.c.
 * Current implementation: FreeRTOS on ESP-IDF (osal_freertos.c).
 *
 * None of these functions may be called from an interrupt handler.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Timeout values, in milliseconds. */
#define OSAL_NO_WAIT       0u
#define OSAL_WAIT_FOREVER  UINT32_MAX

/* Core selection for osal_task_create(). */
#define OSAL_CORE_ANY      (-1)

typedef struct osal_task  *osal_task_t;
typedef struct osal_mutex *osal_mutex_t;
typedef struct osal_queue *osal_queue_t;

/* ---- Tasks ------------------------------------------------------------ */

typedef void (*osal_task_fn)(void *arg);

/*
 * Start a task.
 *   stack_bytes  stack size in bytes (2048 is a small task, 4096 is typical).
 *   priority     1 (low) to 20 (high); a higher number preempts a lower one.
 *   core         0, 1, ... or OSAL_CORE_ANY.
 * The task ends when fn returns. Returns NULL on failure (out of memory or
 * a core number the chip does not have).
 */
osal_task_t osal_task_create(const char *name, osal_task_fn fn, void *arg,
                             uint32_t stack_bytes, int priority, int core);

/*
 * Smallest amount of stack, in bytes, the task has ever had free.
 * Pass NULL for the calling task. Near zero means the stack is too small.
 * Do not pass the handle of a task that has already ended.
 */
uint32_t osal_task_stack_free(osal_task_t task);

/* Core the caller is running on, and how many cores the chip has. */
int osal_core_id(void);
int osal_core_count(void);

/* ---- Time ------------------------------------------------------------- */

/* Block the calling task. Rounded up to the RTOS tick (10 ms by default). */
void osal_sleep_ms(uint32_t ms);

/* Milliseconds since boot. */
uint64_t osal_time_ms(void);

/* ---- Mutex ------------------------------------------------------------ */

/* Not recursive: a task must not lock a mutex it already holds. */
osal_mutex_t osal_mutex_create(void);
void         osal_mutex_delete(osal_mutex_t m);
/* Returns false if the mutex was not obtained within timeout_ms. */
bool         osal_mutex_lock(osal_mutex_t m, uint32_t timeout_ms);
void         osal_mutex_unlock(osal_mutex_t m);

/* ---- Queue ------------------------------------------------------------ */

/* Fixed-size FIFO. Items are copied in and out (item_size bytes each). */
osal_queue_t osal_queue_create(uint32_t length, uint32_t item_size);
void         osal_queue_delete(osal_queue_t q);
/* Returns false if the queue stayed full for timeout_ms. */
bool         osal_queue_send(osal_queue_t q, const void *item, uint32_t timeout_ms);
/* Returns false if nothing arrived within timeout_ms. */
bool         osal_queue_recv(osal_queue_t q, void *item, uint32_t timeout_ms);
/* Number of items waiting in the queue. */
uint32_t     osal_queue_count(osal_queue_t q);

#ifdef __cplusplus
}
#endif

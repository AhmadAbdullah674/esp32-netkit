/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/*
 * diag - memory and task statistics on the console.
 *
 * Output looks like:
 *   [diag] heap free=298112 min=296040 largest_block=110592 (bytes)
 *   [diag]   consumer         core=0   prio=5  stack_free=1620
 *
 * The per-task lines need CONFIG_FREERTOS_USE_TRACE_FACILITY=y in
 * sdkconfig.defaults; without it only the heap line is printed.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Print the statistics once, now. */
void diag_print(void);

/* The heap figures as numbers, in bytes. */
typedef struct {
    uint32_t free;              /* now */
    uint32_t lowest;            /* the least there has been since start-up */
    uint32_t largest_block;     /* the biggest single piece that could be allocated now */
} diag_heap_t;

void diag_get_heap(diag_heap_t *heap);

/* Print the statistics every period_ms from a low-priority background task.
 * Returns false if the task could not be started or is already running. */
bool diag_start(uint32_t period_ms);

#ifdef __cplusplus
}
#endif

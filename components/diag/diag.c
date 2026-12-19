/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

#include "diag.h"

#include <stdio.h>
#include <stdlib.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"
#include "osal.h"

static uint32_t s_period_ms;
static bool s_running;

void diag_print(void)
{
    printf("[diag] heap free=%u min=%u largest_block=%u (bytes)\n",
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT),
           (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_8BIT),
           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));

#if configUSE_TRACE_FACILITY
    UBaseType_t capacity = uxTaskGetNumberOfTasks() + 4;   /* room for tasks created meanwhile */
    TaskStatus_t *tasks = malloc(capacity * sizeof(TaskStatus_t));
    if (tasks == NULL) {
        return;
    }
    UBaseType_t count = uxTaskGetSystemState(tasks, capacity, NULL);
    for (UBaseType_t i = 0; i < count; i++) {
        char core[4] = "any";
        BaseType_t core_id = xTaskGetCoreID(tasks[i].xHandle);
        if (core_id >= 0 && core_id < configNUMBER_OF_CORES) {
            snprintf(core, sizeof(core), "%d", (int)core_id);
        }
        printf("[diag]   %-16s core=%-3s prio=%-2u stack_free=%u\n",
               tasks[i].pcTaskName, core,
               (unsigned)tasks[i].uxCurrentPriority,
               (unsigned)(tasks[i].usStackHighWaterMark * sizeof(StackType_t)));
    }
    free(tasks);
#endif
}

void diag_get_heap(diag_heap_t *heap)
{
    heap->free = (uint32_t)heap_caps_get_free_size(MALLOC_CAP_8BIT);
    heap->lowest = (uint32_t)heap_caps_get_minimum_free_size(MALLOC_CAP_8BIT);
    heap->largest_block = (uint32_t)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
}

static void diag_task(void *arg)
{
    (void)arg;
    for (;;) {
        osal_sleep_ms(s_period_ms);
        diag_print();
    }
}

bool diag_start(uint32_t period_ms)
{
    if (s_running || period_ms == 0) {
        return false;
    }
    s_period_ms = period_ms;
    s_running = osal_task_create("diag", diag_task, NULL, 3072, 1, OSAL_CORE_ANY) != NULL;
    return s_running;
}

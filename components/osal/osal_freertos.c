/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/* osal implementation for FreeRTOS on ESP-IDF. */

#include "osal.h"

#include <stdlib.h>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_timer.h"

/* Milliseconds to ticks, rounded up so a wait is never shorter than asked. */
static TickType_t to_ticks(uint32_t ms)
{
    if (ms == OSAL_WAIT_FOREVER) {
        return portMAX_DELAY;
    }
    uint64_t ticks = ((uint64_t)ms + portTICK_PERIOD_MS - 1) / portTICK_PERIOD_MS;
    if (ticks >= portMAX_DELAY) {
        ticks = portMAX_DELAY - 1;
    }
    return (TickType_t)ticks;
}

/* ---- Tasks ------------------------------------------------------------ */

typedef struct {
    osal_task_fn fn;
    void *arg;
} task_start_t;

/* FreeRTOS task functions must never return; this lets osal tasks do so. */
static void task_trampoline(void *param)
{
    task_start_t start = *(task_start_t *)param;
    free(param);
    start.fn(start.arg);
    vTaskDelete(NULL);
}

osal_task_t osal_task_create(const char *name, osal_task_fn fn, void *arg,
                             uint32_t stack_bytes, int priority, int core)
{
    if (fn == NULL || priority < 0 || priority >= configMAX_PRIORITIES) {
        return NULL;
    }

    BaseType_t core_id;
    if (core == OSAL_CORE_ANY) {
        core_id = tskNO_AFFINITY;
    } else if (core >= 0 && core < configNUMBER_OF_CORES) {
        core_id = core;
    } else {
        return NULL;
    }

    task_start_t *start = malloc(sizeof(*start));
    if (start == NULL) {
        return NULL;
    }
    start->fn = fn;
    start->arg = arg;

    TaskHandle_t handle = NULL;
    if (xTaskCreatePinnedToCore(task_trampoline, name ? name : "task", stack_bytes,
                                start, (UBaseType_t)priority, &handle, core_id) != pdPASS) {
        free(start);
        return NULL;
    }
    return (osal_task_t)handle;
}

uint32_t osal_task_stack_free(osal_task_t task)
{
    return (uint32_t)uxTaskGetStackHighWaterMark((TaskHandle_t)task) * sizeof(StackType_t);
}

int osal_core_id(void)
{
    return (int)xPortGetCoreID();
}

int osal_core_count(void)
{
    return configNUMBER_OF_CORES;
}

/* ---- Time ------------------------------------------------------------- */

void osal_sleep_ms(uint32_t ms)
{
    vTaskDelay(to_ticks(ms));
}

uint64_t osal_time_ms(void)
{
    return (uint64_t)(esp_timer_get_time() / 1000);
}

/* ---- Mutex ------------------------------------------------------------ */

osal_mutex_t osal_mutex_create(void)
{
    return (osal_mutex_t)xSemaphoreCreateMutex();
}

void osal_mutex_delete(osal_mutex_t m)
{
    if (m != NULL) {
        vSemaphoreDelete((SemaphoreHandle_t)m);
    }
}

bool osal_mutex_lock(osal_mutex_t m, uint32_t timeout_ms)
{
    return xSemaphoreTake((SemaphoreHandle_t)m, to_ticks(timeout_ms)) == pdTRUE;
}

void osal_mutex_unlock(osal_mutex_t m)
{
    xSemaphoreGive((SemaphoreHandle_t)m);
}

/* ---- Queue ------------------------------------------------------------ */

osal_queue_t osal_queue_create(uint32_t length, uint32_t item_size)
{
    if (length == 0 || item_size == 0) {
        return NULL;
    }
    return (osal_queue_t)xQueueCreate(length, item_size);
}

void osal_queue_delete(osal_queue_t q)
{
    if (q != NULL) {
        vQueueDelete((QueueHandle_t)q);
    }
}

bool osal_queue_send(osal_queue_t q, const void *item, uint32_t timeout_ms)
{
    return xQueueSend((QueueHandle_t)q, item, to_ticks(timeout_ms)) == pdTRUE;
}

bool osal_queue_recv(osal_queue_t q, void *item, uint32_t timeout_ms)
{
    return xQueueReceive((QueueHandle_t)q, item, to_ticks(timeout_ms)) == pdTRUE;
}

uint32_t osal_queue_count(osal_queue_t q)
{
    return (uint32_t)uxQueueMessagesWaiting((QueueHandle_t)q);
}

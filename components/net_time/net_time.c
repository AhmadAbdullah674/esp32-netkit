/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

#include "net_time.h"

#include <stdio.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_sntp.h"

#define EARLIEST_VALID  1704067200      /* 2024-01-01 00:00:00 UTC */

/* The SNTP client keeps the pointer to the server name. */
static char s_server[64];

bool net_time_is_set(void)
{
    return time(NULL) >= EARLIEST_VALID;
}

void net_time_set(int64_t unix_seconds)
{
    struct timeval tv = { .tv_sec = (time_t)unix_seconds, .tv_usec = 0 };
    settimeofday(&tv, NULL);
}

int64_t net_time_now(void)
{
    return (int64_t)time(NULL);
}

void net_time_text(char *buf, size_t cap)
{
    time_t now = time(NULL);
    struct tm tm;
    gmtime_r(&now, &tm);
    if (buf == NULL || strftime(buf, cap, "%Y-%m-%d %H:%M:%S UTC", &tm) == 0) {
        if (buf != NULL && cap > 0) {
            buf[0] = '\0';
        }
    }
}

bool net_time_sync_from(const char *server, uint32_t timeout_ms)
{
    if (server == NULL || server[0] == '\0' || strlen(server) >= sizeof(s_server)) {
        return false;
    }
    if (esp_sntp_enabled()) {
        esp_sntp_stop();
    }
    snprintf(s_server, sizeof(s_server), "%s", server);
    esp_sntp_setoperatingmode(ESP_SNTP_OPMODE_POLL);
    esp_sntp_setservername(0, s_server);
    sntp_set_sync_status(SNTP_SYNC_STATUS_RESET);
    esp_sntp_init();

    /* The status turns to COMPLETED when an answer has set the clock. */
    TickType_t end = xTaskGetTickCount() + pdMS_TO_TICKS(timeout_ms);
    for (;;) {
        if (sntp_get_sync_status() == SNTP_SYNC_STATUS_COMPLETED) {
            return true;
        }
        if ((int32_t)(end - xTaskGetTickCount()) <= 0) {
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(50));
    }
}

bool net_time_sync(uint32_t timeout_ms)
{
    return net_time_sync_from(NET_TIME_DEFAULT_SERVER, timeout_ms);
}

# SPDX-FileCopyrightText: 2026 Ahmad Abdullah
# SPDX-License-Identifier: Apache-2.0

idf_component_register(SRCS "osal_freertos.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES esp_timer)

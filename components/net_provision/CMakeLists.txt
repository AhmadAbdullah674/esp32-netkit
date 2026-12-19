# SPDX-FileCopyrightText: 2026 Ahmad Abdullah
# SPDX-License-Identifier: Apache-2.0

idf_component_register(SRCS "net_provision.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES net_wifi storage esp_driver_uart)

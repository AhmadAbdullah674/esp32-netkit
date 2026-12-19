# SPDX-FileCopyrightText: 2026 Ahmad Abdullah
# SPDX-License-Identifier: Apache-2.0

idf_component_register(SRCS "net_wifi.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES storage net_socket esp_wifi esp_netif esp_event nvs_flash esp_timer)

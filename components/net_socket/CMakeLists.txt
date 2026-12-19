# SPDX-FileCopyrightText: 2026 Ahmad Abdullah
# SPDX-License-Identifier: Apache-2.0

idf_component_register(SRCS "net_socket.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES lwip esp_netif esp_timer)

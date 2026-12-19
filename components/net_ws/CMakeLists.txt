# SPDX-FileCopyrightText: 2026 Ahmad Abdullah
# SPDX-License-Identifier: Apache-2.0

# The client behind ws_connect() is chosen in menuconfig ("Kit: WebSocket
# client"). The kit's framing is always built: the HTTP server uses it.
set(srcs "net_ws.c")
if(CONFIG_NET_WS_IMPL_ESPRESSIF)
    list(APPEND srcs "net_ws_esp.c")
endif()

# Both sets of requirements are always listed: ESP-IDF reads them before the
# configuration is known. What is not called is left out when linking.
idf_component_register(SRCS ${srcs}
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES net_http net_tls net_socket mbedtls osal esp_hw_support
                                     tcp_transport esp-tls storage lwip)

# SPDX-FileCopyrightText: 2026 Ahmad Abdullah
# SPDX-License-Identifier: Apache-2.0

# The server behind the calls is chosen in menuconfig ("Kit: HTTP server").
if(CONFIG_NET_HTTP_SERVER_IMPL_ESPRESSIF)
    set(server "net_http_server_esp.c")
else()
    set(server "net_http_server.c")
endif()

# Both sets of requirements are always listed: ESP-IDF reads them before the
# configuration is known. What is not called is left out when linking.
idf_component_register(SRCS ${server}
                       INCLUDE_DIRS "include"
                       REQUIRES net_ws
                       PRIV_REQUIRES net_http net_tls net_socket osal
                                     esp_http_server esp_https_server esp_event storage lwip)

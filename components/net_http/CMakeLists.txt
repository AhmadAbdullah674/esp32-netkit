# SPDX-FileCopyrightText: 2026 Ahmad Abdullah
# SPDX-License-Identifier: Apache-2.0

# The client behind the calls is chosen in menuconfig ("Kit: HTTP client").
if(CONFIG_NET_HTTP_IMPL_ESPRESSIF)
    set(client "net_http_esp.c")
else()
    set(client "net_http.c")
endif()

# Both sets of requirements are always listed: ESP-IDF reads them before the
# configuration is known. What is not called is left out when linking.
idf_component_register(SRCS "net_http_common.c" ${client}
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES net_tls net_socket
                                     esp_http_client storage lwip mbedtls)

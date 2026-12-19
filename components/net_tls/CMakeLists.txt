# SPDX-FileCopyrightText: 2026 Ahmad Abdullah
# SPDX-License-Identifier: Apache-2.0

set(srcs "net_tls.c" "net_conn.c")
if(CONFIG_MBEDTLS_DYNAMIC_BUFFER)
    list(APPEND srcs "net_tls_dynamic.c")
endif()

idf_component_register(SRCS ${srcs}
                       INCLUDE_DIRS "include"
                       REQUIRES net_socket
                       PRIV_REQUIRES mbedtls lwip osal storage)

if(CONFIG_MBEDTLS_DYNAMIC_BUFFER)
    # For esp_mbedtls_dynamic_impl.h, which says how large a buffer is.
    idf_component_get_property(mbedtls_dir mbedtls COMPONENT_DIR)
    target_include_directories(${COMPONENT_LIB} PRIVATE "${mbedtls_dir}/port/dynamic")
endif()

# net_tls.c counts the allocations of mbedTLS that fail.
target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=esp_mbedtls_mem_calloc")

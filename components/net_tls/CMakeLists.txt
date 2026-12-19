# SPDX-FileCopyrightText: 2026 Ahmad Abdullah
# SPDX-License-Identifier: Apache-2.0

idf_component_register(SRCS "net_tls.c" "net_conn.c"
                       INCLUDE_DIRS "include"
                       REQUIRES net_socket
                       PRIV_REQUIRES mbedtls lwip osal storage)

# SPDX-FileCopyrightText: 2026 Ahmad Abdullah
# SPDX-License-Identifier: Apache-2.0

idf_component_register(SRCS "main.cpp"
                       PRIV_REQUIRES storage net_wifi net_provision net_socket net_http net_http_server osal diag)

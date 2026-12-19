# SPDX-FileCopyrightText: 2026 Ahmad Abdullah
# SPDX-License-Identifier: Apache-2.0

# WHOLE_ARCHIVE keeps every TEST_CASE in the binary.
# The root certificate is not built in: ./run.sh internet stores
# ../root_ca.pem on the board, where net_tls reads it.
idf_component_register(SRCS "internet_main.c" "test_https_public.c"
                       PRIV_REQUIRES unity osal diag storage net_wifi net_provision net_socket
                                     net_time net_tls net_http
                       WHOLE_ARCHIVE)

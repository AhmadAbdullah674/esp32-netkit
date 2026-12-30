# SPDX-FileCopyrightText: 2026 Ahmad Abdullah
# SPDX-License-Identifier: Apache-2.0

idf_component_register(SRCS "main.c" "cam_http.c"
                       PRIV_REQUIRES storage net_wifi net_provision net_http_server net_socket osal diag
                                     frame_src video stream_http arducam)

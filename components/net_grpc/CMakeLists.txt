# SPDX-FileCopyrightText: 2026 Ahmad Abdullah
# SPDX-License-Identifier: Apache-2.0

# net_http2 and nanopb appear in this component's own header (the header
# type and pb_msgdesc_t), so they are public requirements.
idf_component_register(SRCS "net_grpc.c"
                       INCLUDE_DIRS "include"
                       REQUIRES net_http2 nanopb
                       PRIV_REQUIRES net_socket osal)

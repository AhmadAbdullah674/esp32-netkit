# SPDX-FileCopyrightText: 2026 Ahmad Abdullah
# SPDX-License-Identifier: Apache-2.0

# ws_t (net_ws.h) is what this component hands out, so net_ws is a public
# requirement.
idf_component_register(SRCS "net_ws_h2.c"
                       INCLUDE_DIRS "include"
                       REQUIRES net_ws
                       PRIV_REQUIRES net_http net_tls net_socket nghttp2 osal)

# SPDX-FileCopyrightText: 2026 Ahmad Abdullah
# SPDX-License-Identifier: Apache-2.0

# net_http (its URL parser and the request and reply structures) is part of
# this component's own header, so it is a public requirement.
idf_component_register(SRCS "net_http2.c"
                       INCLUDE_DIRS "include"
                       REQUIRES net_http
                       PRIV_REQUIRES net_tls net_socket nghttp2)

# SPDX-FileCopyrightText: 2026 Ahmad Abdullah
# SPDX-License-Identifier: Apache-2.0

idf_component_register(SRCS "frame_src.c" "frame_src_synth.c" "frame_src_http.c" "camera/frame_src_camera.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES osal net_http net_socket arducam)

# SPDX-FileCopyrightText: 2026 Ahmad Abdullah
# SPDX-License-Identifier: Apache-2.0

idf_component_register(SRCS "video_pipeline.c"
                       INCLUDE_DIRS "include"
                       REQUIRES frame_src
                       PRIV_REQUIRES h264_ipcm h264e fmp4)

idf_component_register(SRCS "video_pipeline.c"
                       INCLUDE_DIRS "include"
                       REQUIRES frame_src
                       PRIV_REQUIRES h264_ipcm fmp4)

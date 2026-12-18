idf_component_register(SRCS "main.c"
                       PRIV_REQUIRES storage net_wifi net_provision net_http_server net_socket osal diag
                                     frame_src video stream_http)

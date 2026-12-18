idf_component_register(SRCS "stream_http.c"
                       INCLUDE_DIRS "include"
                       REQUIRES video net_http_server
                       PRIV_REQUIRES osal)

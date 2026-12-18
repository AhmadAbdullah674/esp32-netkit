idf_component_register(SRCS "net_socket.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES lwip esp_netif esp_timer)

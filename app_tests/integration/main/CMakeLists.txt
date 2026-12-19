# SPDX-FileCopyrightText: 2026 Ahmad Abdullah
# SPDX-License-Identifier: Apache-2.0

# The TLS tests need the test certificates (certs/, git-ignored). Make them
# if they are missing. Not during ESP-IDF's first pass over this file, which
# only collects component names.
set(certs "${CMAKE_CURRENT_LIST_DIR}/../../../certs")
if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    idf_build_get_property(python PYTHON)
    execute_process(COMMAND ${python} "${CMAKE_CURRENT_LIST_DIR}/../../../tools/make_certs.py" --quiet
                    RESULT_VARIABLE certs_result)
    if(NOT certs_result EQUAL 0)
        message(FATAL_ERROR "tools/make_certs.py failed; run it by hand to see why")
    endif()
endif()

# WHOLE_ARCHIVE keeps every TEST_CASE in the binary.
# test_routes.c: the board-side handlers, shared with app_tests.
idf_component_register(SRCS "integration_main.c" "test_net_socket_live.c" "test_net_http_live.c"
                            "test_net_ws_live.c" "test_net_server_live.c" "test_net_http2_live.c"
                            "test_net_grpc_live.c" "test_net_ws_h2_live.c" "test_stress_live.c"
                            "../../main/test_routes.c"
                       INCLUDE_DIRS "../../main"
                       PRIV_REQUIRES unity osal diag storage net_wifi net_provision net_socket
                                     net_time net_tls net_http net_ws net_http_server
                                     net_http2 net_grpc net_ws_h2 nanopb
                       EMBED_TXTFILES "${certs}/root_ca.pem" "${certs}/board.pem" "${certs}/board.key"
                       WHOLE_ARCHIVE)

# The messages of the gRPC tests, turned into kit_test.pb.c/.h by the build.
kit_proto("kit_test.proto")

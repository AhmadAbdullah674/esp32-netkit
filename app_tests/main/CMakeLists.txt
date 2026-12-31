# SPDX-FileCopyrightText: 2026 Ahmad Abdullah
# SPDX-License-Identifier: Apache-2.0

# The TLS tests need the test certificates (certs/, git-ignored). Make them
# if they are missing. Not during ESP-IDF's first pass over this file, which
# only collects component names.
set(certs "${CMAKE_CURRENT_LIST_DIR}/../../certs")
if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    idf_build_get_property(python PYTHON)
    execute_process(COMMAND ${python} "${CMAKE_CURRENT_LIST_DIR}/../../tools/make_certs.py" --quiet
                    RESULT_VARIABLE certs_result)
    if(NOT certs_result EQUAL 0)
        message(FATAL_ERROR "tools/make_certs.py failed; run it by hand to see why")
    endif()
endif()

# WHOLE_ARCHIVE keeps every TEST_CASE in the binary; the linker would
# otherwise drop them because nothing calls them by name.
idf_component_register(SRCS "app_tests_main.c" "test_osal.c" "test_storage.c" "test_net_socket.c" "test_net_wifi.c"
                            "test_net_web.c" "test_routes.c"
                            "test_net_provision.c"
                            "test_net_http_head.c"
                            "test_video.c" "test_nanopb.c" "test_arducam.c" "test_cam3a.c" "test_tnr.c"
                            "test_h264e.c"
                       PRIV_REQUIRES unity osal diag storage net_wifi net_socket
                                     net_time net_tls net_http net_ws net_http_server
                                     net_provision
                                     h264_ipcm fmp4 frame_src video stream_http nanopb arducam cam3a tnr h264e
                       EMBED_TXTFILES "${certs}/root_ca.pem" "${certs}/board.pem" "${certs}/board.key"
                       WHOLE_ARCHIVE)

# The clock for the TLS tests when there is no network to ask: the time of
# the last CMake run.
string(TIMESTAMP build_time "%s" UTC)
target_compile_definitions(${COMPONENT_LIB} PRIVATE KIT_BUILD_TIME=${build_time})

# The message of the protobuf tests, shared with the integration tests:
# the build turns it into kit_test.pb.c and kit_test.pb.h.
kit_proto("../integration/main/kit_test.proto")

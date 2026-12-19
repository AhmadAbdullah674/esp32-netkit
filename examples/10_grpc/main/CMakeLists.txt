# SPDX-FileCopyrightText: 2026 Ahmad Abdullah
# SPDX-License-Identifier: Apache-2.0

# The example talks to the test server on your computer over TLS, so it
# needs the kit's test root certificate (certs/root_ca.pem, git-ignored).
# Make it if it is missing. Not during ESP-IDF's first pass over this file,
# which only collects component names.
set(certs "${CMAKE_CURRENT_LIST_DIR}/../../../certs")
if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    idf_build_get_property(python PYTHON)
    execute_process(COMMAND ${python} "${CMAKE_CURRENT_LIST_DIR}/../../../tools/make_certs.py" --quiet
                    RESULT_VARIABLE certs_result)
    if(NOT certs_result EQUAL 0)
        message(FATAL_ERROR "tools/make_certs.py failed; run it by hand to see why")
    endif()
endif()

idf_component_register(SRCS "main.c"
                       PRIV_REQUIRES storage net_wifi net_provision net_socket net_time net_tls
                                     net_grpc nanopb osal diag
                       EMBED_TXTFILES "${certs}/root_ca.pem")

# The messages: hello.proto becomes hello.pb.c and hello.pb.h (in
# build/proto/main/), compiled into this component.
kit_proto("hello.proto")

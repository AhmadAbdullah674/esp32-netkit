# SPDX-FileCopyrightText: 2026 Ahmad Abdullah
# SPDX-License-Identifier: Apache-2.0

# nanopb: protobuf messages in C, for small devices.
#
# A plain C library, not an ESP-IDF component, so this file says how to
# build it from the copy setup.sh fetches into third_party/nanopb (the
# pinned version is in setup.sh). Nothing is downloaded during a build.
#
# An app that uses protobuf lists this component and its .proto files:
#
#     idf_component_register(SRCS "main.c" PRIV_REQUIRES nanopb ...)
#     kit_proto("sensor.proto")           # tools/kit_proto.cmake
#
# Apps that do not are not affected: this component is built only when
# another one requires it.

set(nanopb_dir "${CMAKE_CURRENT_LIST_DIR}/../../third_party/nanopb")

# Not during ESP-IDF's first pass, which reads this file for every app to
# collect component names, also for apps that do not use protobuf.
if(NOT CMAKE_BUILD_EARLY_EXPANSION AND NOT EXISTS "${nanopb_dir}/pb_encode.c")
    message(FATAL_ERROR "third_party/nanopb is missing. Run ./setup.sh from the repo root to fetch it.")
endif()

idf_component_register(SRCS "${nanopb_dir}/pb_common.c" "${nanopb_dir}/pb_encode.c" "${nanopb_dir}/pb_decode.c"
                       INCLUDE_DIRS "${nanopb_dir}")

# These change the layout of nanopb's structures, so every file that
# includes pb.h must see them: PUBLIC. See Kconfig for what they do.
if(CONFIG_NANOPB_NO_ERRMSG)
    target_compile_definitions(${COMPONENT_LIB} PUBLIC PB_NO_ERRMSG=1)
endif()
if(CONFIG_NANOPB_WITHOUT_64BIT)
    target_compile_definitions(${COMPONENT_LIB} PUBLIC PB_WITHOUT_64BIT=1)
endif()

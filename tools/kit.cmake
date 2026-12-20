# SPDX-FileCopyrightText: 2026 Ahmad Abdullah
# SPDX-License-Identifier: Apache-2.0

# Shared project setup. Include it before ESP-IDF's project.cmake:
#
#   include(../../tools/kit.cmake)
#   include($ENV{IDF_PATH}/tools/cmake/project.cmake)
#
# It adds the repo's components, the third-party ones in third_party/,
# and stacks the configuration defaults:
#   1. tools/sdkconfig.kit                    (every app, every board)
#   2. boards/<BOARD>/sdkconfig.defaults      (flash size, partition table)
#   3. <app>/sdkconfig.defaults               (if present)
#   4. tools/sdkconfig.debug                  (only with -D KIT_DEBUG=1, see run.sh debug)
#   5. tools/sdkconfig.espressif              (only with -D KIT_ESPRESSIF=1, see run.sh integration)
#   6. tools/sdkconfig.many_tls               (only with -D KIT_MANY_TLS=1, see run.sh integration)
#   7. tools/sdkconfig.heap_check             (only with -D KIT_HEAP_CHECK=1, see run.sh integration)
# Later files win. Defaults only apply when sdkconfig is created: after
# changing them, delete the app's sdkconfig (./run.sh <app> clean).
#
# The board is a folder under boards/: BOARD=<name> ./run.sh ..., or
# idf.py -D BOARD=<name>. The default is devkit_v1. See docs/boards.md.

get_filename_component(KIT_ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)

set(EXTRA_COMPONENT_DIRS "${KIT_ROOT}/components")

# Third-party code fetched by setup.sh at pinned versions (THIRD_PARTY in
# setup.sh). It is used from disk; nothing is downloaded during a build.
#
# KIT_THIRD_PARTY lists the ones that are ESP-IDF components as they come.
# nghttp2 and nanopb are plain C libraries and are not listed:
# components/nghttp2 and components/nanopb say how to build them, and look
# for them only when an app uses them, so that apps without HTTP/2 or
# protobuf build without them.
set(KIT_THIRD_PARTY littlefs)
foreach(_kit_dep ${KIT_THIRD_PARTY})
    if(NOT EXISTS "${KIT_ROOT}/third_party/${_kit_dep}/CMakeLists.txt")
        message(FATAL_ERROR
            "third_party/${_kit_dep} is missing. Run ./setup.sh from ${KIT_ROOT} to fetch it.")
    endif()
    list(APPEND EXTRA_COMPONENT_DIRS "${KIT_ROOT}/third_party/${_kit_dep}")
endforeach()

# kit_proto(): .proto files into C code (nanopb) for the apps that ask for it.
include("${CMAKE_CURRENT_LIST_DIR}/kit_proto.cmake")

# Stops a build with CONFIG_MBEDTLS_DYNAMIC_BUFFER=y in which anything but
# net_tls opens TLS sessions.
include("${CMAKE_CURRENT_LIST_DIR}/kit_tls_check.cmake")

if(NOT BOARD)
    set(BOARD "devkit_v1")
endif()
set(KIT_BOARD_DIR "${KIT_ROOT}/boards/${BOARD}")
if(NOT EXISTS "${KIT_BOARD_DIR}/sdkconfig.defaults")
    message(FATAL_ERROR "Unknown board '${BOARD}': no ${KIT_BOARD_DIR}/sdkconfig.defaults")
endif()

# The board decides the chip. Say so explicitly: left to itself, ESP-IDF takes
# the chip from the app's sdkconfig, which belongs to the default board, before
# it looks at the board's defaults.
set(_kit_chip "esp32")
file(STRINGS "${KIT_BOARD_DIR}/sdkconfig.defaults" _kit_chip_line REGEX "^CONFIG_IDF_TARGET=")
if(_kit_chip_line MATCHES "^CONFIG_IDF_TARGET=\"([^\"]+)\"")
    set(_kit_chip "${CMAKE_MATCH_1}")
endif()
if(IDF_TARGET AND NOT IDF_TARGET STREQUAL _kit_chip)
    message(FATAL_ERROR
        "Board '${BOARD}' has the chip ${_kit_chip}, but this build is for ${IDF_TARGET}. "
        "Choose the board with BOARD=<name> ./run.sh ..., or delete ${CMAKE_BINARY_DIR} and build again.")
endif()
set(IDF_TARGET "${_kit_chip}" CACHE STRING "IDF Build Target")
set(ENV{IDF_TARGET} "${_kit_chip}")

set(_kit_defaults "${KIT_ROOT}/tools/sdkconfig.kit" "${KIT_BOARD_DIR}/sdkconfig.defaults")

# The partition table path must be absolute, because apps sit at different depths.
if(EXISTS "${KIT_BOARD_DIR}/partitions.csv")
    set(_kit_generated "${CMAKE_BINARY_DIR}/kit_board.defaults")
    file(WRITE "${_kit_generated}"
         "CONFIG_PARTITION_TABLE_CUSTOM_FILENAME=\"${KIT_BOARD_DIR}/partitions.csv\"\n")
    list(APPEND _kit_defaults "${_kit_generated}")
endif()

if(EXISTS "${CMAKE_SOURCE_DIR}/sdkconfig.defaults")
    list(APPEND _kit_defaults "${CMAKE_SOURCE_DIR}/sdkconfig.defaults")
endif()

if(KIT_DEBUG)
    list(APPEND _kit_defaults "${KIT_ROOT}/tools/sdkconfig.debug")
endif()
if(KIT_ESPRESSIF)
    list(APPEND _kit_defaults "${KIT_ROOT}/tools/sdkconfig.espressif")
endif()
if(KIT_MANY_TLS)
    list(APPEND _kit_defaults "${KIT_ROOT}/tools/sdkconfig.many_tls")
endif()
if(KIT_HEAP_CHECK)
    list(APPEND _kit_defaults "${KIT_ROOT}/tools/sdkconfig.heap_check")
endif()

set(SDKCONFIG_DEFAULTS "${_kit_defaults}")

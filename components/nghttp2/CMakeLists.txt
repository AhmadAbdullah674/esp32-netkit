# SPDX-FileCopyrightText: 2026 Ahmad Abdullah
# SPDX-License-Identifier: Apache-2.0

# nghttp2: HTTP/2 framing and header compression.
#
# A plain C library, not an ESP-IDF component, so this file says how to
# build it from the copy setup.sh fetches into third_party/nghttp2 (the
# pinned version is in setup.sh). Nothing is downloaded during a build.
#
# Only the library in lib/ is built, without its tools and servers. An app
# pays for it only if it uses it: this component is built when another one
# requires it (net_http2 does), and the linker keeps only what is called.
#
# Size, measured in the integration test build (ESP-IDF v6.0, Dec 2026):
# 63 KB of flash (36 KB of code, 27 KB of tables, of which 18.5 KB is for
# decoding compressed header text), 24 bytes of static RAM. With the kit's
# usual compiler settings the app would be 17 KB larger; the two settings at
# the end of this file make the difference.

set(nghttp2_dir "${CMAKE_CURRENT_LIST_DIR}/../../third_party/nghttp2")

# Not during ESP-IDF's first pass, which reads this file for every app to
# collect component names, also for apps that do not use HTTP/2.
if(NOT CMAKE_BUILD_EARLY_EXPANSION AND NOT EXISTS "${nghttp2_dir}/lib/nghttp2_session.c")
    message(FATAL_ERROR "third_party/nghttp2 is missing. Run ./setup.sh from the repo root to fetch it.")
endif()

file(GLOB nghttp2_srcs "${nghttp2_dir}/lib/*.c")

idf_component_register(SRCS ${nghttp2_srcs}
                       INCLUDE_DIRS "${nghttp2_dir}/lib/includes"
                       PRIV_REQUIRES lwip)

# nghttp2ver.h is made from a template; the version number is read from
# nghttp2's own CMakeLists.txt.
file(STRINGS "${nghttp2_dir}/CMakeLists.txt" nghttp2_project_line
     REGEX "^project\\(nghttp2 VERSION [0-9]+\\.[0-9]+\\.[0-9]+")
if(NOT nghttp2_project_line MATCHES "VERSION ([0-9]+)\\.([0-9]+)\\.([0-9]+)")
    message(FATAL_ERROR "Cannot read the nghttp2 version from ${nghttp2_dir}/CMakeLists.txt")
endif()
set(PACKAGE_VERSION "${CMAKE_MATCH_1}.${CMAKE_MATCH_2}.${CMAKE_MATCH_3}")
math(EXPR PACKAGE_VERSION_NUM
     "(${CMAKE_MATCH_1} << 16) | (${CMAKE_MATCH_2} << 8) | ${CMAKE_MATCH_3}" OUTPUT_FORMAT HEXADECIMAL)
configure_file("${nghttp2_dir}/lib/includes/nghttp2/nghttp2ver.h.in"
               "${CMAKE_CURRENT_BINARY_DIR}/include/nghttp2/nghttp2ver.h" @ONLY)
target_include_directories(${COMPONENT_LIB} PUBLIC "${CMAKE_CURRENT_BINARY_DIR}/include")

# What nghttp2's configure step would have found out:
#   htonl() and friends come from <arpa/inet.h> (lwIP),
#   clock_gettime(CLOCK_MONOTONIC) exists (used to limit the rate of resets).
target_compile_definitions(${COMPONENT_LIB} PRIVATE
                           HAVE_ARPA_INET_H=1
                           HAVE_CLOCK_GETTIME=1
                           HAVE_DECL_CLOCK_MONOTONIC=1)

# Smaller code: this library is not what a user of the kit debugs, so it is
# always built for size (11 KB less than with the kit's default, -Og).
target_compile_options(${COMPONENT_LIB} PRIVATE -Os)

# nghttp2 checks its own state with assert() in over 100 places. Each check
# stays and still stops the program, but without the file name, function
# name and source text that ESP-IDF's assert() normally stores (5.5 KB).
# The backtrace printed at the stop still leads to the line:
# ./run.sh <app> decode ADDR...
# (This is the macro ESP-IDF's assert.h looks at; assertions switched off
# for the whole app stay off.)
target_compile_definitions(${COMPONENT_LIB} PRIVATE CONFIG_COMPILER_OPTIMIZATION_ASSERTIONS_SILENT=1)

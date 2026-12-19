# SPDX-FileCopyrightText: 2026 Ahmad Abdullah
# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.22)

# Integration tests: the board on Wi-Fi against servers on the computer.
# Run with: ./run.sh integration
include(../../tools/kit.cmake)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
idf_build_set_property(MINIMAL_BUILD ON)
project(integration_tests)

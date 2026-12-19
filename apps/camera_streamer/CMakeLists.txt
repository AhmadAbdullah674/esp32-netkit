# SPDX-FileCopyrightText: 2026 Ahmad Abdullah
# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.22)

# Repo components, board settings and configuration defaults.
include(../../tools/kit.cmake)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
# Build only main and what it depends on.
idf_build_set_property(MINIMAL_BUILD ON)
project(camera_streamer)

# SPDX-FileCopyrightText: 2026 Ahmad Abdullah
# SPDX-License-Identifier: Apache-2.0

# The OV2640's tables of register values are read from Espressif's
# esp32-camera, which setup.sh fetches into third_party/esp32-camera (the
# pinned version is in setup.sh). Only two of its headers are used; none of
# its code is built, and nothing is downloaded during a build.
set(camera_dir "${CMAKE_CURRENT_LIST_DIR}/../../third_party/esp32-camera/sensors/private_include")

# Not during ESP-IDF's first pass, which reads this file for every app to
# collect component names, also for apps that use no camera.
if(NOT CMAKE_BUILD_EARLY_EXPANSION AND NOT EXISTS "${camera_dir}/ov2640_settings.h")
    message(FATAL_ERROR "third_party/esp32-camera is missing. Run ./setup.sh from the repo root to fetch it.")
endif()

idf_component_register(SRCS "arducam.c"
                       INCLUDE_DIRS "include"
                       PRIV_INCLUDE_DIRS "${camera_dir}"
                       PRIV_REQUIRES osal cam3a tnr esp_driver_spi esp_driver_i2c)

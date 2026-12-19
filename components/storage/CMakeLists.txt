# SPDX-FileCopyrightText: 2026 Ahmad Abdullah
# SPDX-License-Identifier: Apache-2.0

# LittleFS itself comes from third_party/littlefs, fetched by setup.sh
# and added to the build by tools/kit.cmake.
idf_component_register(SRCS "storage_littlefs.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES littlefs)

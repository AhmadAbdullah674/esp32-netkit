# SPDX-FileCopyrightText: 2026 Ahmad Abdullah
# SPDX-License-Identifier: Apache-2.0

idf_component_register(SRCS "arducam.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES osal esp_driver_spi esp_driver_i2c)

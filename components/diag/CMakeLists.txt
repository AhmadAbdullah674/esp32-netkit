# SPDX-FileCopyrightText: 2026 Ahmad Abdullah
# SPDX-License-Identifier: Apache-2.0

# esp_gdbstub is listed so that apps using diag can be debugged with
# "./run.sh <app> debug". It adds no code unless the debug overlay enables it.
idf_component_register(SRCS "diag.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES osal esp_gdbstub)

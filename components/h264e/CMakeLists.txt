# SPDX-FileCopyrightText: 2026 Ahmad Abdullah
# SPDX-License-Identifier: Apache-2.0

idf_component_register(SRCS "h264e.c"
                       INCLUDE_DIRS "include")

# The kit's builds optimise for debugging (-Og), which leaves the small
# helpers of this file as calls for every sample and every value. An
# encoder is where the processor's time goes, so this file alone is built
# for speed. That costs about 1.4 KB of flash.
target_compile_options(${COMPONENT_LIB} PRIVATE -O2)

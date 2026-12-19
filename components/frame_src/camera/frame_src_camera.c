/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/* frame_src_camera: the place for the OV2640 driver. Nothing here yet:
 * see README.md in this folder for what it has to do. */

#include "frame_src.h"

frame_src_t *frame_src_camera(void)
{
    frame_src_set_error("no camera driver in this build yet (components/frame_src/camera)");
    return NULL;
}

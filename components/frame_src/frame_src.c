/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/* frame_src: what the sources share. */

#include "frame_src.h"

#include <stdio.h>

static char s_error[96] = "";

const char *frame_src_last_error(void)
{
    return s_error;
}

void frame_src_set_error(const char *text)
{
    snprintf(s_error, sizeof(s_error), "%s", text != NULL ? text : "");
}

/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/* Defaults for erps_port.h that need code. Empty when a NOS replaces them. */
#include "erps_internal.h"

#ifdef ERPS_PORT_DEFAULT_LOG
#include <stdio.h>

void erps_port_default_log(int level, unsigned cat, const char *ring, const char *text)
{
    fprintf(stderr, "%-7s erps[%s] %s: %s\n", erps_log_level_str((erps_log_level_t)level), ring,
            erps_cat_str(cat), text);
}
#else
typedef int erps_port_no_default_log; /* C does not allow an empty source file */
#endif

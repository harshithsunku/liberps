/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
/* ERPS daemon for Linux bridges. All of it is erps_main(); a NOS does the same with its own table. */
#include "platform/linux/lnx.h"

#include <stdio.h>

int main(int argc, char **argv)
{
    lnx_t *l = lnx_create();
    if (!l) {
        perror("erpsd");
        return 1;
    }
    int rc = erps_main(argc, argv, &lnx_platform, l);
    lnx_destroy(l);
    return rc;
}

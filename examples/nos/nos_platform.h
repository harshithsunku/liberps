/* SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors */
/* SPDX-License-Identifier: Apache-2.0 */
#ifndef NOS_PLATFORM_H
#define NOS_PLATFORM_H

#include "mock_sdk.h"

#include <erps/erps_rt.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The context of the platform functions: whatever they need. */
struct nos {
    mock_switch_t *sw;
    erps_rt_t *rt; /* set by the platform function open() */
};

extern const erps_platform_t nos_platform;

#ifdef __cplusplus
}
#endif

#endif

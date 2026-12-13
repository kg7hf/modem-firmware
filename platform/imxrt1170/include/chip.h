/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * The i.MX RT1176's register definitions for the core being built: NXP's
 * device header (third_party/nxp-device) plus CMSIS-Core(M).  The build
 * defines CPU_MIMXRT1176DVMAA_cm7 or CPU_MIMXRT1176DVMAA_cm4
 * (platform/imxrt1170/platform.cmake).
 */

#ifndef CHIP_H
#define CHIP_H

#if defined( CPU_MIMXRT1176DVMAA_cm7 )
    #include "MIMXRT1176_cm7.h"
#elif defined( CPU_MIMXRT1176DVMAA_cm4 )
    #include "MIMXRT1176_cm4.h"
#else
    #error "Define CPU_MIMXRT1176DVMAA_cm7 or CPU_MIMXRT1176DVMAA_cm4"
#endif

#endif /* CHIP_H */

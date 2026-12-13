/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * The Cortex-M7's MPU and data cache, from SystemInit: before .data and .bss
 * are set up, so this touches no globals.
 *
 * Privileged code (all of it: the FreeRTOS port is the plain ARM_CM7 one)
 * keeps the default memory map where no region applies: the TCMs (never
 * cached), the peripherals (device). The regions:
 *   0  FLASH   0x30000000 16 MB  normal, write-back, read-only (code and
 *                                constants execute and read in place)
 *   1  OCRAM   0x20200000  2 MB  normal, non-cacheable, shareable, no
 *                                execute: the M4's TCM as the M7 sees it and
 *                                OCRAM1/2, where the cores will meet
 *   2  SDRAM   0x80000000 64 MB  no access until the SEMC has started it
 *                                (vMpuSdramReady), then normal, write-back
 *                                write-allocate, no execute. Only this core
 *                                and no DMA touch it; memory the M4 or a DMA
 *                                engine reads gets a non-cacheable region of
 *                                its own when that arrives.
 */

#include <stdint.h>

#include "chip.h"

#define mpuREGION_FLASH     0U
#define mpuREGION_OCRAM     1U
#define mpuREGION_SDRAM     2U

#define mpuFLASH_BASE       0x30000000UL
#define mpuOCRAM_BASE       0x20200000UL
#define mpuSDRAM_BASE       0x80000000UL

/* ARM_MPU_RASR( no execute, access, TEX, shareable, C, B, subregions off,
 * size ): normal write-back write-allocate is TEX 1, C, B; normal
 * non-cacheable is TEX 1; strongly ordered is TEX 0 with neither. */

void vMpuCm7Init( void )
{
    ARM_MPU_Disable();

    ARM_MPU_SetRegionEx( mpuREGION_FLASH, mpuFLASH_BASE,
                         ARM_MPU_RASR( 0U, ARM_MPU_AP_RO, 1U, 0U, 1U, 1U, 0U, ARM_MPU_REGION_SIZE_16MB ) );
    ARM_MPU_SetRegionEx( mpuREGION_OCRAM, mpuOCRAM_BASE,
                         ARM_MPU_RASR( 1U, ARM_MPU_AP_FULL, 1U, 1U, 0U, 0U, 0U, ARM_MPU_REGION_SIZE_2MB ) );
    ARM_MPU_SetRegionEx( mpuREGION_SDRAM, mpuSDRAM_BASE,
                         ARM_MPU_RASR( 1U, ARM_MPU_AP_NONE, 0U, 1U, 0U, 0U, 0U, ARM_MPU_REGION_SIZE_64MB ) );

    ARM_MPU_Enable( MPU_CTRL_PRIVDEFENA_Msk );   /* barriers included */

    if( ( SCB->CCR & SCB_CCR_DC_Msk ) == 0UL )
    {
        SCB_EnableDCache();   /* invalidates first */
    }
}

/* The SEMC has the SDRAM up: open it, cached. */
void vMpuSdramReady( void )
{
    ARM_MPU_SetRegionEx( mpuREGION_SDRAM, mpuSDRAM_BASE,
                         ARM_MPU_RASR( 1U, ARM_MPU_AP_FULL, 1U, 0U, 1U, 1U, 0U, ARM_MPU_REGION_SIZE_64MB ) );
    __DSB();
    __ISB();
}

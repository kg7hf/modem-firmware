/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * The M7 starts the M4: the M4's clock, its image, the hand-off block, then
 * its release from reset. The M4's log ring is printed by hal::cores::poll
 * (hal_cm7.cpp).
 *
 * The M4 image travels inside the M7's (m4_image.S): its TCM part
 * (vectors, time-critical code) and its OCRAM part (the rest of the code and
 * .data's load image), each copied to where the M4 linked it
 * (cm4/MIMXRT1176_cm4_tcm.ld, include/memory_map.h).
 *
 * The clock is NXP's for this board: SYS_PLL3's PFD3 at 480 MHz x 18 / 22
 * = 392.7 MHz, the M4's clock root on it. SYS_PLL3 itself is running: the
 * boot ROM leaves it on (the SEMC's root uses its PFD0).
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "chip.h"
#include "m4_handoff.h"
#include "memory_map.h"

#define m4CCM_ROOT_M4             1U
#define m4M4_MUX_SYS_PLL3_PFD3    4U
#define m4PFD3                    3U
#define m4PFD3_FRAC               22U     /* 480 MHz x 18 / 22 */
#define m4SYS_PLL3_HZ             480000000UL

extern const uint8_t m4_itcm_image[];
extern const uint8_t m4_itcm_image_end[];
extern const uint8_t m4_ocram_image[];
extern const uint8_t m4_ocram_image_end[];

/* CLOCK_InitPfd for SYS_PLL3's PFD3: gate it, set the fraction, toggle its
 * update bit, ungate it and wait for its stable flag to change. */
static void prvPll3Pfd3( void )
{
    const uint32_t ulShift = 8U * m4PFD3;
    const uint32_t ulFracMask = ANADIG_PLL_SYS_PLL3_PFD_PFD0_FRAC_MASK << ulShift;
    const uint32_t ulGateMask = ANADIG_PLL_SYS_PLL3_PFD_PFD0_DIV1_CLKGATE_MASK << ulShift;
    const uint32_t ulStableMask = ANADIG_PLL_SYS_PLL3_PFD_PFD0_STABLE_MASK << ulShift;
    volatile uint32_t * const pulPfd = &ANADIG_PLL->SYS_PLL3_PFD;

    if( ( ( *pulPfd & ulFracMask ) == ( ANADIG_PLL_SYS_PLL3_PFD_PFD0_FRAC( m4PFD3_FRAC ) << ulShift ) ) && ( ( *pulPfd & ulGateMask ) == 0UL ) )
    {
        return;
    }

    const uint32_t ulStable = *pulPfd & ulStableMask;
    *pulPfd |= ulGateMask;
    *pulPfd = ( *pulPfd & ~ulFracMask ) | ( ANADIG_PLL_SYS_PLL3_PFD_PFD0_FRAC( m4PFD3_FRAC ) << ulShift );
    ANADIG_PLL->SYS_PLL3_UPDATE ^= ANADIG_PLL_SYS_PLL3_UPDATE_PFD0_UPDATE_MASK << m4PFD3;
    *pulPfd &= ~ulGateMask;

    while( ( *pulPfd & ulStableMask ) == ulStable )
    {
    }
}

static void prvCopy( uint32_t ulDestination, const uint8_t * pucStart, const uint8_t * pucEnd )
{
    volatile uint32_t * pulTo = ( volatile uint32_t * ) ulDestination;
    const uint32_t * pulFrom = ( const uint32_t * ) pucStart;
    const size_t xWords = ( size_t ) ( ( pucEnd - pucStart ) + 3 ) / 4U;

    for( size_t i = 0; i < xWords; i++ )
    {
        pulTo[ i ] = pulFrom[ i ];
    }
}

/* The image parts' sizes; false if one does not fit where it goes. */
bool xM4ImageFits( uint32_t * pulItcmBytes, uint32_t * pulOcramBytes )
{
    *pulItcmBytes = ( uint32_t ) ( m4_itcm_image_end - m4_itcm_image );
    *pulOcramBytes = ( uint32_t ) ( m4_ocram_image_end - m4_ocram_image );

    return ( *pulItcmBytes <= mmM4_ITCM_SIZE ) && ( *pulOcramBytes <= mmOCRAM2_SIZE );
}

/* The M4's clock: first, as its TCM runs from it. */
void vM4Clock( void )
{
    prvPll3Pfd3();
    CCM->CLOCK_ROOT[ m4CCM_ROOT_M4 ].CONTROL = CCM_CLOCK_ROOT_CONTROL_MUX( m4M4_MUX_SYS_PLL3_PFD3 ) | CCM_CLOCK_ROOT_CONTROL_DIV( 0U );
    __DSB();
}

/* The hand-off block, then the image. */
void vM4Load( const uint32_t pulChipUid[ 3 ], uint64_t ullBootId )
{
    /* The hand-off block only: the rest of the shared area belongs to its
     * owners (the render mailbox, the receive region), which may already
     * be running. */
    M4Handoff_t * const pxHandoff = ( M4Handoff_t * ) mmSHARED_M7;
    volatile uint32_t * pulBlock = ( volatile uint32_t * ) pxHandoff;

    for( size_t i = 0; i < ( sizeof( M4Handoff_t ) / 4U ); i++ )
    {
        pulBlock[ i ] = 0UL;
    }

    pxHandoff->version = m4hoVERSION;
    pxHandoff->mcu_hz = ( m4SYS_PLL3_HZ / m4PFD3_FRAC ) * 18UL;
    pxHandoff->chip_uid[ 0 ] = pulChipUid[ 0 ];
    pxHandoff->chip_uid[ 1 ] = pulChipUid[ 1 ];
    pxHandoff->chip_uid[ 2 ] = pulChipUid[ 2 ];
    pxHandoff->boot_id[ 0 ] = ( uint32_t ) ullBootId;
    pxHandoff->boot_id[ 1 ] = ( uint32_t ) ( ullBootId >> 32U );
    __DMB();
    pxHandoff->magic = m4hoMAGIC;

    prvCopy( mmOCRAM2_BASE, m4_ocram_image, m4_ocram_image_end );
    prvCopy( mmM4_ITCM_M7, m4_itcm_image, m4_itcm_image_end );
    __DSB();
}

/* The M4's boot address, then the release: NXP's MCMGR sequence for this
 * chip, which releases a held M4 and resets one already running (released
 * by a debugger). The boot address is the ITCM's system-bus address
 * (0x20200000), as NXP's examples give it: with the M4's own code-bus
 * address (0x1FFE0000) its first vector fetch failed, the M4 locked up and
 * the chip reset. Its vectors point to the code-bus addresses, which it
 * uses from then on (its SystemInit sets VTOR to its own address). */
void vM4Release( void )
{
    IOMUXC_LPSR_GPR->GPR0 = IOMUXC_LPSR_GPR_GPR0_CM4_INIT_VTOR_LOW( mmM4_ITCM_M7 >> 3U );
    IOMUXC_LPSR_GPR->GPR1 = IOMUXC_LPSR_GPR_GPR1_CM4_INIT_VTOR_HIGH( mmM4_ITCM_M7 >> 16U );

    if( ( SRC->SCR & SRC_SCR_BT_RELEASE_M4_MASK ) == 0UL )
    {
        SRC->SCR |= SRC_SCR_BT_RELEASE_M4_MASK;
    }
    else
    {
        SRC->CTRL_M4CORE = SRC_CTRL_M4CORE_SW_RESET_MASK;
    }

    __DSB();
}

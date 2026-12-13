/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * Stage 1 (first-stage boot loader) for the STM32MP157-DK1.
 *
 * The boot ROM loads this image from the SD card's fsbl1 partition into
 * SYSRAM.  It brings up what stage 2 needs and the ROM does not:
 *   1. clocks (the same tree the firmware has always set);
 *   2. the DDR3L (ddr_stm32mp1.c), and a quick memory test;
 *   3. the M4 image from the card's m4 partition (m4_image.h), copied with its
 *      header to the top of the DDR and checked, for stage 2 to start; a
 *      missing or bad one does not stop the boot (stage 2 reports it);
 *   4. stage 2 from the card's ssbl partition (stage2_image.h): header
 *      checked, image copied into DDR, CRC checked;
 *   5. a jump to stage 2's entry point, with the MMU and caches off (stage 2
 *      starts as from reset).
 *
 * Between steps 2 and 3 it listens on the console for a moment: if
 * boot/stm32mp15/tools/fsbl_update.py is calling, it takes a new stage 2 or
 * M4 image over the UART and writes it to its partition first
 * (fsbl_update.c).
 *
 * Without a valid stage 2 on the card it stops at step 4 and waits, with the
 * DDR up, for an update over the UART or a debugger: a debugger can load a
 * stage-2 ELF straight into DDR and start it (README.md).
 *
 * No FreeRTOS: interrupts stay disabled.
 */

#include <stdint.h>

#include "stm32mp1xx.h"
#include "board.h"
#include "clock.h"
#include "console.h"
#include "led.h"
#include "storage/sd_card.h"
#include "ddr.h"
#include "stage2_image.h"
#include "fsbl_update.h"

/* Every boot: data bus, address bus, and a pattern over the first 1 MB (the
 * full 512 MB test takes about a minute: set fsblFULL_DDR_TEST to 1). */
#ifndef fsblFULL_DDR_TEST
    #define fsblFULL_DDR_TEST    0
#endif
#define fsblTEST_BYTES           ( ( fsblFULL_DDR_TEST != 0 ) ? ddrSIZE : 0x100000UL )

/* How long every boot listens for fsbl_update.py, which calls continuously. */
#define fsblUPDATE_WINDOW_US     50000UL

#define fsblSCTLR_M              ( 1UL << 0 )
#define fsblSCTLR_C              ( 1UL << 2 )
#define fsblSCTLR_Z              ( 1UL << 11 )
#define fsblSCTLR_I              ( 1UL << 12 )

/*-----------------------------------------------------------*/

/* The start-up code's vectors point at the FreeRTOS handlers.  Stage 1 runs
 * with interrupts disabled and makes no SVC calls. */
void FreeRTOS_IRQ_Handler( void )
{
    for( ; ; )
    {
    }
}

void FreeRTOS_SWI_Handler( void )
{
    for( ; ; )
    {
    }
}
/*-----------------------------------------------------------*/

/* zlib's CRC-32, bit by bit: 100 KB takes a few milliseconds. */
uint32_t ulFsblCRC32( uint32_t ulCRC,
                      const volatile uint8_t * pucData,
                      uint32_t ulLength )
{
    ulCRC = ~ulCRC;

    for( uint32_t i = 0; i < ulLength; i++ )
    {
        ulCRC ^= pucData[ i ];

        for( uint32_t ulBit = 0; ulBit < 8UL; ulBit++ )
        {
            ulCRC = ( ulCRC >> 1 ) ^ ( 0xEDB88320UL & ( 0UL - ( ulCRC & 1UL ) ) );
        }
    }

    return ~ulCRC;
}

/* One block, with retries: the first read after a card's initialisation
 * has been seen to fail once on the DK1. */
static int32_t prvReadBlock( uint32_t ulBlock,
                             void * pvBuffer )
{
    int32_t lResult = -1;

    for( uint32_t ulAttempt = 0; ( ulAttempt < 3UL ) && ( lResult != 0 ); ulAttempt++ )
    {
        lResult = lSDReadBlock( ulBlock, pvBuffer );
    }

    return lResult;
}

static uint32_t prvGet32( const volatile uint8_t * pucBytes )
{
    return ( uint32_t ) pucBytes[ 0 ] | ( ( uint32_t ) pucBytes[ 1 ] << 8 ) |
           ( ( uint32_t ) pucBytes[ 2 ] << 16 ) | ( ( uint32_t ) pucBytes[ 3 ] << 24 );
}

int32_t lFsblParseHeader( const volatile uint8_t * pucBlock,
                          Stage2Header_t * pxHeader )
{
    pxHeader->ulMagic = prvGet32( &pucBlock[ 0 ] );
    pxHeader->ulVersion = prvGet32( &pucBlock[ 4 ] );
    pxHeader->ulLoadAddress = prvGet32( &pucBlock[ 8 ] );
    pxHeader->ulEntry = prvGet32( &pucBlock[ 12 ] );
    pxHeader->ulImageBytes = prvGet32( &pucBlock[ 16 ] );
    pxHeader->ulImageCRC = prvGet32( &pucBlock[ 20 ] );
    pxHeader->ulReserved = prvGet32( &pucBlock[ 24 ] );
    pxHeader->ulHeaderCRC = prvGet32( &pucBlock[ 28 ] );

    if( ( pxHeader->ulMagic != ssblMAGIC ) || ( pxHeader->ulVersion != ssblVERSION ) )
    {
        vConsolePrintf( "  Stage 2 none (magic 0x%08x)\r\n", ( unsigned ) pxHeader->ulMagic );
        return -1;
    }

    if( ulFsblCRC32( 0, pucBlock, 28 ) != pxHeader->ulHeaderCRC )
    {
        vConsolePrintf( "  Stage 2 header CRC wrong\r\n" );
        return -1;
    }

    /* The image, and the entry point, inside the DDR and the partition. */
    if( ( pxHeader->ulLoadAddress < ddrBASE ) ||
        ( pxHeader->ulImageBytes > ( ( ssblPARTITION_LBAS * sdBLOCK_SIZE ) - sizeof( Stage2Header_t ) ) ) ||
        ( pxHeader->ulImageBytes > ( ( ddrBASE + ddrSIZE ) - pxHeader->ulLoadAddress ) ) ||
        ( pxHeader->ulEntry < pxHeader->ulLoadAddress ) ||
        ( pxHeader->ulEntry >= ( pxHeader->ulLoadAddress + pxHeader->ulImageBytes ) ) )
    {
        vConsolePrintf( "  Stage 2 header out of range: load 0x%08x, %u bytes, entry 0x%08x\r\n",
                        ( unsigned ) pxHeader->ulLoadAddress, ( unsigned ) pxHeader->ulImageBytes,
                        ( unsigned ) pxHeader->ulEntry );
        return -1;
    }

    return 0;
}

int32_t lFsblParseM4Header( const volatile uint8_t * pucBlock,
                            M4ImageHeader_t * pxHeader )
{
    pxHeader->ulMagic = prvGet32( &pucBlock[ 0 ] );
    pxHeader->ulVersion = prvGet32( &pucBlock[ 4 ] );
    pxHeader->ulRetramBytes = prvGet32( &pucBlock[ 8 ] );
    pxHeader->ulSram2Bytes = prvGet32( &pucBlock[ 12 ] );
    pxHeader->ulImageBytes = prvGet32( &pucBlock[ 16 ] );
    pxHeader->ulImageCRC = prvGet32( &pucBlock[ 20 ] );
    pxHeader->ulReserved = prvGet32( &pucBlock[ 24 ] );
    pxHeader->ulHeaderCRC = prvGet32( &pucBlock[ 28 ] );

    if( ( pxHeader->ulMagic != m4imgMAGIC ) || ( pxHeader->ulVersion != m4imgVERSION ) )
    {
        vConsolePrintf( "  M4      none (magic 0x%08x)\r\n", ( unsigned ) pxHeader->ulMagic );
        return -1;
    }

    if( ulFsblCRC32( 0, pucBlock, 28 ) != pxHeader->ulHeaderCRC )
    {
        vConsolePrintf( "  M4      header CRC wrong\r\n" );
        return -1;
    }

    /* Each part inside its memory; both together inside the partition (and
     * so inside the staging area, which is as large). */
    if( ( pxHeader->ulRetramBytes == 0UL ) || ( pxHeader->ulRetramBytes > m4imgRETRAM_MAX ) ||
        ( pxHeader->ulSram2Bytes > m4imgSRAM2_MAX ) ||
        ( pxHeader->ulImageBytes != ( pxHeader->ulRetramBytes + pxHeader->ulSram2Bytes ) ) )
    {
        vConsolePrintf( "  M4      header out of range: %u bytes RETRAM, %u SRAM2, %u in all\r\n",
                        ( unsigned ) pxHeader->ulRetramBytes, ( unsigned ) pxHeader->ulSram2Bytes,
                        ( unsigned ) pxHeader->ulImageBytes );
        return -1;
    }

    return 0;
}
/*-----------------------------------------------------------*/

/* Copy the m4 partition, header included, to m4imgSTAGING and check it,
 * for core 0 to start.  Without a good image the staging header is cleared,
 * so core 0 never starts what an earlier boot left in the DDR. */
static void prvLoadM4( void )
{
    static uint8_t ucBlock[ sdBLOCK_SIZE ] __attribute__( ( aligned( 4 ) ) );
    volatile uint8_t * const pucStaging = ( volatile uint8_t * ) m4imgSTAGING;
    M4ImageHeader_t xHeader = { 0 };
    const uint64_t ullStart = ullClockNowUs();
    uint32_t ulBlocks;
    uint32_t ulCRC;

    for( uint32_t i = 0; i < m4imgHEADER_BYTES; i++ )
    {
        pucStaging[ i ] = 0U;
    }

    if( prvReadBlock( m4imgFIRST_LBA, ucBlock ) != 0 )
    {
        vConsolePrintf( "  M4      cannot read LBA %u\r\n", ( unsigned ) m4imgFIRST_LBA );
        return;
    }

    if( lFsblParseM4Header( ucBlock, &xHeader ) != 0 )
    {
        return;
    }

    ulBlocks = ( m4imgHEADER_BYTES + xHeader.ulImageBytes + sdBLOCK_SIZE - 1UL ) / sdBLOCK_SIZE;

    for( uint32_t ulBlock = 0; ulBlock < ulBlocks; ulBlock++ )
    {
        if( ( ulBlock != 0UL ) && ( prvReadBlock( m4imgFIRST_LBA + ulBlock, ucBlock ) != 0 ) )
        {
            vConsolePrintf( "  M4      read failed at LBA %u\r\n", ( unsigned ) ( m4imgFIRST_LBA + ulBlock ) );
            pucStaging[ 0 ] = 0U;
            return;
        }

        for( uint32_t i = 0; i < sdBLOCK_SIZE; i++ )
        {
            pucStaging[ ( ulBlock * sdBLOCK_SIZE ) + i ] = ucBlock[ i ];
        }
    }

    __DSB();
    ulCRC = ulFsblCRC32( 0, &pucStaging[ m4imgHEADER_BYTES ], xHeader.ulImageBytes );

    if( ulCRC != xHeader.ulImageCRC )
    {
        vConsolePrintf( "  M4      image CRC 0x%08x, header says 0x%08x\r\n", ( unsigned ) ulCRC,
                        ( unsigned ) xHeader.ulImageCRC );
        pucStaging[ 0 ] = 0U;
        return;
    }

    vConsolePrintf( "  M4      %u + %u bytes to 0x%08x in %u ms, CRC 0x%08x ok\r\n",
                    ( unsigned ) xHeader.ulRetramBytes, ( unsigned ) xHeader.ulSram2Bytes, ( unsigned ) m4imgSTAGING,
                    ( unsigned ) ( ( ullClockNowUs() - ullStart ) / 1000ULL ), ( unsigned ) ulCRC );
}
/*-----------------------------------------------------------*/

/* Load stage 2 from the ssbl partition into DDR.  Returns 0 with *pxHeader
 * filled in, or prints why not and returns -1.  The card is initialised. */
static int32_t prvLoadStage2( Stage2Header_t * pxHeader )
{
    static uint8_t ucBlock[ sdBLOCK_SIZE ] __attribute__( ( aligned( 4 ) ) );
    volatile uint8_t * pucDestination;
    uint32_t ulDone;
    uint32_t ulBlock;
    uint32_t ulCRC;
    uint64_t ullStart;
    int32_t lResult;

    lResult = prvReadBlock( ssblFIRST_LBA, ucBlock );

    if( lResult != 0 )
    {
        vConsolePrintf( "  Stage 2 cannot read LBA %u (%d)\r\n", ( unsigned ) ssblFIRST_LBA, ( int ) lResult );
        return -1;
    }

    if( lFsblParseHeader( ucBlock, pxHeader ) != 0 )
    {
        return -1;
    }

    /* Copy: the first block holds the header and the image's start. */
    ullStart = ullClockNowUs();
    pucDestination = ( volatile uint8_t * ) pxHeader->ulLoadAddress;
    ulDone = 0;
    ulBlock = ssblFIRST_LBA;

    for( ; ; )
    {
        const uint32_t ulOffset = ( ulBlock == ssblFIRST_LBA ) ? sizeof( Stage2Header_t ) : 0UL;
        uint32_t ulCount = sdBLOCK_SIZE - ulOffset;

        if( ulCount > ( pxHeader->ulImageBytes - ulDone ) )
        {
            ulCount = pxHeader->ulImageBytes - ulDone;
        }

        for( uint32_t i = 0; i < ulCount; i++ )
        {
            pucDestination[ ulDone + i ] = ucBlock[ ulOffset + i ];
        }

        ulDone += ulCount;

        if( ulDone >= pxHeader->ulImageBytes )
        {
            break;
        }

        ulBlock++;

        if( prvReadBlock( ulBlock, ucBlock ) != 0 )
        {
            vConsolePrintf( "  Stage 2 read failed at LBA %u\r\n", ( unsigned ) ulBlock );
            return -1;
        }
    }

    __DSB();
    ulCRC = ulFsblCRC32( 0, pucDestination, pxHeader->ulImageBytes );

    if( ulCRC != pxHeader->ulImageCRC )
    {
        vConsolePrintf( "  Stage 2 image CRC 0x%08x, header says 0x%08x\r\n", ( unsigned ) ulCRC,
                        ( unsigned ) pxHeader->ulImageCRC );
        return -1;
    }

    vConsolePrintf( "  Stage 2 %u bytes to 0x%08x in %u ms, CRC 0x%08x ok\r\n",
                    ( unsigned ) pxHeader->ulImageBytes, ( unsigned ) pxHeader->ulLoadAddress,
                    ( unsigned ) ( ( ullClockNowUs() - ullStart ) / 1000ULL ), ( unsigned ) ulCRC );
    return 0;
}

/* The card, then the M4 image (core 0 reports it if there is none), then
 * stage 2.  Returns 0 with *pxHeader filled in once stage 2 is in the DDR. */
static int32_t prvLoadImages( Stage2Header_t * pxHeader )
{
    SDCardInfo_t xCard = { 0 };
    const int32_t lResult = lSDInit( &xCard );

    if( lResult != 0 )
    {
        vConsolePrintf( "  SD      no card (%d)\r\n", ( int ) lResult );
        return -1;
    }

    vConsolePrintf( "  SD      %u blocks, %s, %u kHz\r\n", ( unsigned ) xCard.ulBlockCount,
                    ( xCard.ucHighCapacity != 0U ) ? "SDHC/SDXC" : "SDSC", ( unsigned ) ( xCard.ulClockHz / 1000UL ) );
    prvLoadM4();
    return prvLoadStage2( pxHeader );
}
/*-----------------------------------------------------------*/

/* Hand over as from reset: caches written back and off, MMU off.  The image
 * was written to DDR uncached, so nothing of it is in the caches. */
static void __attribute__( ( noreturn ) ) prvJump( uint32_t ulEntry )
{
    void ( * const pxEntry )( void ) = ( void ( * )( void ) ) ulEntry;

    vConsolePrintf( "  Stage 2 jump to 0x%08x\r\n", ( unsigned ) ulEntry );
    vClockDelayUs( 2000UL );   /* the last characters out of the UART */

    vCacheCleanInvalidateAll();
    __set_SCTLR( __get_SCTLR() & ~( fsblSCTLR_M | fsblSCTLR_C | fsblSCTLR_I | fsblSCTLR_Z ) );
    __ISB();
    __set_ICIALLU( 0UL );
    __set_TLBIALL( 0UL );
    __set_BPIALL( 0UL );
    __DSB();
    __ISB();

    pxEntry();

    for( ; ; )
    {
    }
}

/* The DDR failed: LED on, nothing else to do. */
static void __attribute__( ( noreturn ) ) prvStop( void )
{
    for( ; ; )
    {
        vLEDSet( 1UL );
    }
}

/* DDR up, no stage 2: blink and wait for an update over the UART (or a
 * debugger), then boot what it wrote. */
static void __attribute__( ( noreturn ) ) prvWaitForUpdate( void )
{
    Stage2Header_t xHeader = { 0 };
    uint64_t ullToggle = ullClockNowUs();

    for( ; ; )
    {
        if( ( ullClockNowUs() - ullToggle ) >= 500000ULL )
        {
            vLEDToggle();
            ullToggle = ullClockNowUs();
        }

        if( lFsblUpdatePoll() != 0 )
        {
            if( ( lFsblUpdate() == 0 ) && ( prvLoadImages( &xHeader ) == 0 ) )
            {
                prvJump( xHeader.ulEntry );
            }

            vConsolePrintf( "  Stage 2 not started; DDR up, waiting for an update or a debugger\r\n" );
        }
    }
}
/*-----------------------------------------------------------*/

int main( void )
{
    DDRReport_t xReport = { 0 };
    Stage2Header_t xHeader = { 0 };
    uint32_t ulFirstBad = 0;
    uint32_t ulErrors;
    uint64_t ullStart;
    int32_t lResult;

    vConsoleInit( boardCONSOLE_BAUD_RATE );
    vLEDInit();
    ( void ) SystemClock_Config();

    vBoardPrintInfo( "Stage 1 (FSBL) on STM32MP157 Cortex-A7" );

    lResult = lDDRInit( &xReport );
    vConsolePrintf( "  DDR     supplies were BUCK2 0x%02x REFDDR 0x%02x LDO3 0x%02x; PLL2 R %u kHz\r\n",
                    ( unsigned ) xReport.ucBuck2, ( unsigned ) xReport.ucRefDDR, ( unsigned ) xReport.ucLDO3,
                    ( unsigned ) ( xReport.ulPLL2RHz / 1000UL ) );

    if( lResult != 0 )
    {
        vConsolePrintf( "  DDR     FAILED: %s (%d), detail 0x%08x\r\n", pcDDRErrorText( lResult ), ( int ) lResult,
                        ( unsigned ) xReport.ulDetail );
        prvStop();
    }

    ullStart = ullClockNowUs();
    ulErrors = ulDDRTest( fsblTEST_BYTES, &ulFirstBad );
    vConsolePrintf( "  DDR     up in %u us, 512 MB at 0x%08x; test (buses, %u MB) %s in %u ms",
                    ( unsigned ) xReport.ulInitUs, ( unsigned ) ddrBASE, ( unsigned ) ( fsblTEST_BYTES >> 20 ),
                    ( ulErrors == 0UL ) ? "passed" : "FAILED", ( unsigned ) ( ( ullClockNowUs() - ullStart ) / 1000ULL ) );

    if( ulErrors != 0UL )
    {
        vConsolePrintf( ": %u bad words, first at 0x%08x\r\n", ( unsigned ) ulErrors, ( unsigned ) ulFirstBad );
        prvStop();
    }

    vConsolePrintf( "\r\n" );

    /* fsbl_update.py calling?  A failed update leaves the card as it was
     * (or, if writing failed part-way, fails stage 2's CRC below). */
    ullStart = ullClockNowUs();

    while( ( ullClockNowUs() - ullStart ) < fsblUPDATE_WINDOW_US )
    {
        if( lFsblUpdatePoll() != 0 )
        {
            ( void ) lFsblUpdate();
            break;
        }
    }

    if( prvLoadImages( &xHeader ) != 0 )
    {
        vConsolePrintf( "  Stage 2 not started; DDR up, waiting for an update or a debugger\r\n" );
        prvWaitForUpdate();
    }

    prvJump( xHeader.ulEntry );
}

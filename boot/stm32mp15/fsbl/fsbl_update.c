/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * Stage 1's update mode: take a new stage 2 or M4 image over the console
 * UART and write it to the card's ssbl or m4 partition, so the card can be
 * rewritten without the debugger.  The PC side is
 * boot/stm32mp15/tools/fsbl_update.py.
 *
 * Protocol, on the console UART (115200 8N1), PC to board unless noted:
 *   1. Call: the PC sends updateCALL bytes continuously while the board
 *      resets.  Stage 1 listens for a moment every boot (and all the time
 *      while it has no stage 2); updateCALL_COUNT in a row start an update.
 *   2. Board: "  Update  ready" on the console.  The PC stops calling, and
 *      stage 1 drops the rest of the call (updateDRAIN_US of quiet).
 *   3. The .stage2 or .m4img file, one 512-byte block per frame, in order:
 *        u32 block index (from 0), 512 bytes, u32 CRC-32 of the 516 before
 *      (little-endian, zlib's CRC-32).  Block 0 starts with the image's
 *      header: its magic says which partition (MFS2 ssbl, MFM4 m4), and it
 *      gives the number of blocks.
 *      Board, after each frame: ACK (next frame), NAK (send it again), or
 *      CAN (header refused: update over).  Text from the board never holds
 *      these bytes.  A repeated frame (the ACK was lost) is ACKed again.
 *   4. Board: once the whole image has arrived and its CRC matches, it
 *      writes the partition, reads each block back, and prints "  Update  done" or
 *      why not.  Then stage 1 boots as usual, from the card.
 *
 * Only ssbl or m4 is written; stage 1 itself (fsbl1/fsbl2) and the GPT are
 * not.
 * The image is gathered in DDR first, so a broken transfer leaves the card
 * as it was.  A write that fails part-way leaves an image that fails its
 * CRC: without a stage 2 stage 1 then waits for another update; without an
 * M4 image core 0 starts no M4.
 */

#include <stdint.h>

#include "stm32mp1xx.h"
#include "clock.h"
#include "console.h"
#include "storage/sd_card.h"
#include "ddr.h"
#include "stage2_image.h"
#include "fsbl_update.h"

#define updateCALL               0x12U   /* DC2 */
#define updateCALL_COUNT         4UL
#define updateACK                0x06U
#define updateNAK                0x15U
#define updateCAN                0x18U

#define updateFRAME_BYTES        ( 4UL + sdBLOCK_SIZE + 4UL )
#define updateDRAIN_US           200000UL   /* quiet after the call */
#define updateFRAME_WAIT_US      10000000UL /* for a frame to start */
#define updateBYTE_WAIT_US       100000UL   /* between a frame's bytes */
#define updateRESYNC_US          50000UL    /* quiet after a bad frame */
#define updateMAX_BAD_FRAMES     20UL       /* in a row */
#define updateRETRIES            3UL

/* The image is gathered here: clear of stage 2's load address, of the ssbl
 * partition's 8 MiB and of the M4 image (m4imgSTAGING). */
#define updateSTAGING            ( ddrBASE + 0x01000000UL )

#define updateRECEIVE_TIMEOUT    ( -1 )
#define updateRECEIVE_BAD        ( -2 )

/*-----------------------------------------------------------*/

static int32_t prvGetByte( uint32_t ulTimeoutUs )
{
    const uint64_t ullStart = ullClockNowUs();
    int32_t lChar;

    do
    {
        lChar = lConsoleGetChar();
    } while( ( lChar < 0 ) && ( ( ullClockNowUs() - ullStart ) < ulTimeoutUs ) );

    return lChar;
}

/* Drop received characters until the line has been quiet for ulQuietUs. */
static void prvDrain( uint32_t ulQuietUs )
{
    while( prvGetByte( ulQuietUs ) >= 0 )
    {
    }
}

static uint32_t prvGet32( const uint8_t * pucBytes )
{
    return ( uint32_t ) pucBytes[ 0 ] | ( ( uint32_t ) pucBytes[ 1 ] << 8 ) |
           ( ( uint32_t ) pucBytes[ 2 ] << 16 ) | ( ( uint32_t ) pucBytes[ 3 ] << 24 );
}

/* One frame into pucFrame: 0, updateRECEIVE_TIMEOUT (nothing came), or
 * updateRECEIVE_BAD (short, or wrong CRC). */
static int32_t prvReceiveFrame( uint8_t * pucFrame )
{
    int32_t lChar = prvGetByte( updateFRAME_WAIT_US );

    if( lChar < 0 )
    {
        return updateRECEIVE_TIMEOUT;
    }

    pucFrame[ 0 ] = ( uint8_t ) lChar;

    for( uint32_t i = 1; i < updateFRAME_BYTES; i++ )
    {
        lChar = prvGetByte( updateBYTE_WAIT_US );

        if( lChar < 0 )
        {
            return updateRECEIVE_BAD;
        }

        pucFrame[ i ] = ( uint8_t ) lChar;
    }

    if( ulFsblCRC32( 0, pucFrame, updateFRAME_BYTES - 4UL ) != prvGet32( &pucFrame[ updateFRAME_BYTES - 4UL ] ) )
    {
        return updateRECEIVE_BAD;
    }

    return 0;
}

static int32_t prvWriteAndCheck( uint32_t ulBlock,
                                 const uint8_t * pucData,
                                 uint8_t * pucCheck )
{
    int32_t lResult = -1;

    for( uint32_t ulAttempt = 0; ( ulAttempt < updateRETRIES ) && ( lResult != 0 ); ulAttempt++ )
    {
        lResult = lSDWriteBlock( ulBlock, pucData );
    }

    if( lResult != 0 )
    {
        return lResult;
    }

    lResult = -1;

    for( uint32_t ulAttempt = 0; ( ulAttempt < updateRETRIES ) && ( lResult != 0 ); ulAttempt++ )
    {
        lResult = lSDReadBlock( ulBlock, pucCheck );
    }

    if( lResult != 0 )
    {
        return lResult;
    }

    for( uint32_t i = 0; i < sdBLOCK_SIZE; i++ )
    {
        if( pucCheck[ i ] != pucData[ i ] )
        {
            return sdERR_DATA;
        }
    }

    return 0;
}
/*-----------------------------------------------------------*/

int32_t lFsblUpdatePoll( void )
{
    static uint32_t ulInARow = 0;
    int32_t lChar;

    while( ( lChar = lConsoleGetChar() ) >= 0 )
    {
        ulInARow = ( lChar == ( int32_t ) updateCALL ) ? ( ulInARow + 1UL ) : 0UL;

        if( ulInARow >= updateCALL_COUNT )
        {
            ulInARow = 0;
            return 1;
        }
    }

    return 0;
}
/*-----------------------------------------------------------*/

int32_t lFsblUpdate( void )
{
    static uint8_t ucFrame[ updateFRAME_BYTES ] __attribute__( ( aligned( 4 ) ) );
    static uint8_t ucCheck[ sdBLOCK_SIZE ] __attribute__( ( aligned( 4 ) ) );
    volatile uint8_t * const pucStaging = ( volatile uint8_t * ) updateSTAGING;
    SDCardInfo_t xCard = { 0 };
    Stage2Header_t xStage2 = { 0 };
    M4ImageHeader_t xM4 = { 0 };
    const char * pcPartition = "ssbl";
    uint32_t ulFirstLBA = ssblFIRST_LBA;
    uint32_t ulImageBytes = 0;
    uint32_t ulImageCRC = 0;
    uint32_t ulExpected = 0;
    uint32_t ulBlocks = 1;   /* until block 0's header says */
    uint32_t ulBad = 0;
    uint32_t ulCRC;
    uint64_t ullStart;
    int32_t lResult;

    lResult = lSDInit( &xCard );

    if( lResult != 0 )
    {
        vConsolePrintf( "  Update  no card (%d)\r\n", ( int ) lResult );
        return -1;
    }

    vConsolePrintf( "  Update  ready\r\n" );
    prvDrain( updateDRAIN_US );
    ullStart = ullClockNowUs();

    while( ulExpected < ulBlocks )
    {
        lResult = prvReceiveFrame( ucFrame );

        if( lResult == updateRECEIVE_TIMEOUT )
        {
            vConsolePrintf( "  Update  timed out at block %u of %u; card not written\r\n", ( unsigned ) ulExpected,
                            ( unsigned ) ulBlocks );
            return -1;
        }

        if( lResult != 0 )
        {
            if( ++ulBad > updateMAX_BAD_FRAMES )
            {
                vConsolePrintf( "  Update  %u bad frames in a row; card not written\r\n", ( unsigned ) ulBad );
                return -1;
            }

            prvDrain( updateRESYNC_US );
            vConsolePutChar( ( char ) updateNAK );
            continue;
        }

        ulBad = 0;
        const uint32_t ulIndex = prvGet32( ucFrame );

        if( ulIndex == ulExpected )
        {
            volatile uint8_t * const pucBlock = &pucStaging[ ulIndex * sdBLOCK_SIZE ];

            for( uint32_t i = 0; i < sdBLOCK_SIZE; i++ )
            {
                pucBlock[ i ] = ucFrame[ 4UL + i ];
            }

            if( ulIndex == 0UL )
            {
                /* The header check bounds the image to its partition, so
                 * the staging area too. */
                if( prvGet32( &ucFrame[ 4 ] ) == m4imgMAGIC )
                {
                    lResult = lFsblParseM4Header( pucBlock, &xM4 );
                    pcPartition = "m4";
                    ulFirstLBA = m4imgFIRST_LBA;
                    ulImageBytes = xM4.ulImageBytes;
                    ulImageCRC = xM4.ulImageCRC;
                }
                else
                {
                    lResult = lFsblParseHeader( pucBlock, &xStage2 );
                    ulImageBytes = xStage2.ulImageBytes;
                    ulImageCRC = xStage2.ulImageCRC;
                }

                if( lResult != 0 )
                {
                    vConsolePutChar( ( char ) updateCAN );
                    return -1;
                }

                ulBlocks = ( ( uint32_t ) sizeof( Stage2Header_t ) + ulImageBytes + sdBLOCK_SIZE - 1UL ) / sdBLOCK_SIZE;
            }

            ulExpected++;
            vConsolePutChar( ( char ) updateACK );
        }
        else if( ( ulIndex + 1UL ) == ulExpected )
        {
            vConsolePutChar( ( char ) updateACK );   /* our ACK was lost */
        }
        else
        {
            vConsolePutChar( ( char ) updateNAK );
        }
    }

    __DSB();
    ulCRC = ulFsblCRC32( 0, &pucStaging[ sizeof( Stage2Header_t ) ], ulImageBytes );

    if( ulCRC != ulImageCRC )
    {
        vConsolePrintf( "  Update  image CRC 0x%08x, header says 0x%08x; card not written\r\n", ( unsigned ) ulCRC,
                        ( unsigned ) ulImageCRC );
        return -1;
    }

    vConsolePrintf( "  Update  %u bytes in %u ms, CRC 0x%08x ok; writing %s (%u blocks)\r\n",
                    ( unsigned ) ulImageBytes, ( unsigned ) ( ( ullClockNowUs() - ullStart ) / 1000ULL ),
                    ( unsigned ) ulCRC, pcPartition, ( unsigned ) ulBlocks );

    for( uint32_t ulBlock = 0; ulBlock < ulBlocks; ulBlock++ )
    {
        /* Through SYSRAM, as stage 1 reads the card. */
        for( uint32_t i = 0; i < sdBLOCK_SIZE; i++ )
        {
            ucFrame[ i ] = pucStaging[ ( ulBlock * sdBLOCK_SIZE ) + i ];
        }

        lResult = prvWriteAndCheck( ulFirstLBA + ulBlock, ucFrame, ucCheck );

        if( lResult != 0 )
        {
            vConsolePrintf( "  Update  FAILED at LBA %u (%d)\r\n", ( unsigned ) ( ulFirstLBA + ulBlock ), ( int ) lResult );
            return -1;
        }
    }

    vConsolePrintf( "  Update  done: %u blocks written and verified\r\n", ( unsigned ) ulBlocks );
    return 0;
}

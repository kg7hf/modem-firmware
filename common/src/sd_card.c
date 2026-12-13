/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * The SD card protocol (storage/sd_card.h), portable: the chip's host
 * controller is behind storage/sd_host.h.
 *
 * Sequencing follows TF-A drivers/mmc/mmc.c: identification at about
 * 400 kHz, CMD0, CMD8, ACMD41 with HCS, CMD2, CMD3, CMD9, CMD7, CMD16, then
 * default speed. Single 512-byte blocks: CMD17 and CMD24, then CMD13 until
 * the card is back in the transfer state.
 */

#include <stddef.h>
#include <stdint.h>

#include "storage/sd_card.h"
#include "storage/sd_host.h"

#define sdINIT_HZ                ( 400000UL )
#define sdDATA_HZ                ( 16000000UL )   /* Default speed allows 25 MHz. */

/* OCR and card status bits. */
#define sdOCR_BUSY_DONE          ( 1UL << 31 )
#define sdOCR_CCS                ( 1UL << 30 )
#define sdOCR_HCS                ( 1UL << 30 )
#define sdOCR_3V2_3V4            ( 0x00300000UL )
#define sdCMD8_ARG               ( 0x000001AAUL )   /* 2.7-3.6 V, check pattern 0xAA. */
#define sdR1_READY_FOR_DATA      ( 1UL << 8 )
#define sdR1_STATE( r )          ( ( ( r ) >> 9 ) & 0xFUL )
#define sdR1_STATE_TRAN          ( 4UL )
#define sdR1_ERRORS              ( 0xFDF98008UL )   /* Error bits of the R1 card status. */

#define sdPROGRAM_TIMEOUT_US     ( 1000000UL )

static SDCardInfo_t * pxCard = NULL;
static SDCardInfo_t xCardStore;

/*-----------------------------------------------------------*/

static int32_t prvCommand( uint32_t ulIndex,
                           uint32_t ulArgument,
                           SDHostResponse_t eResponse,
                           uint32_t pulResponse[ 4 ] )
{
    return lSDHostCommand( ulIndex, ulArgument, eResponse, pulResponse );
}
/*-----------------------------------------------------------*/

static int32_t prvAppCommand( uint32_t ulIndex,
                              uint32_t ulArgument,
                              SDHostResponse_t eResponse,
                              uint32_t pulResponse[ 4 ] )
{
    int32_t lResult = prvCommand( 55UL, ( uint32_t ) xCardStore.usRCA << 16, sdhostRESPONSE_R1, pulResponse );

    if( lResult == 0 )
    {
        lResult = prvCommand( ulIndex, ulArgument, eResponse, pulResponse );
    }

    return lResult;
}
/*-----------------------------------------------------------*/

/* Wait until the card is in the transfer state and ready for data
 * (CMD13). After a write this is the end of the card's programming. */
static int32_t prvWaitTransferState( uint32_t ulTimeoutUs )
{
    uint64_t ullDeadline = ullClockNowUs() + ulTimeoutUs;
    uint32_t ulResponse[ 4 ];

    for( ; ; )
    {
        if( prvCommand( 13UL, ( uint32_t ) xCardStore.usRCA << 16, sdhostRESPONSE_R1, ulResponse ) == 0 )
        {
            const uint32_t ulR1 = ulResponse[ 0 ];

            if( ( ulR1 & sdR1_ERRORS ) != 0UL )
            {
                return sdERR_STATE;
            }

            if( ( sdR1_STATE( ulR1 ) == sdR1_STATE_TRAN ) && ( ( ulR1 & sdR1_READY_FOR_DATA ) != 0UL ) )
            {
                return 0;
            }
        }

        if( ullClockNowUs() > ullDeadline )
        {
            return sdERR_STATE;
        }
    }
}
/*-----------------------------------------------------------*/

static uint32_t prvBlockCountFromCSD( const uint32_t * pulCSD )
{
    uint32_t ulStructure = pulCSD[ 0 ] >> 30;

    if( ulStructure == 1UL )
    {
        /* CSD 2.0: C_SIZE = CSD[69:48]; capacity = (C_SIZE + 1) x 512 KiB. */
        uint32_t ulCSize = ( ( pulCSD[ 1 ] & 0x3FUL ) << 16 ) | ( pulCSD[ 2 ] >> 16 );
        return ( ulCSize + 1UL ) * 1024UL;
    }

    if( ulStructure == 0UL )
    {
        /* CSD 1.0: (C_SIZE + 1) x 2^(C_SIZE_MULT + 2) x 2^READ_BL_LEN bytes. */
        uint32_t ulReadBlLen = ( pulCSD[ 1 ] >> 16 ) & 0xFUL;                                /* CSD[83:80] */
        uint32_t ulCSize = ( ( pulCSD[ 1 ] & 0x3FFUL ) << 2 ) | ( pulCSD[ 2 ] >> 30 );       /* CSD[73:62] */
        uint32_t ulMult = ( pulCSD[ 2 ] >> 15 ) & 0x7UL;                                     /* CSD[49:47] */
        uint64_t ullBytes = ( uint64_t ) ( ulCSize + 1UL ) << ( ulMult + 2UL + ulReadBlLen );
        return ( uint32_t ) ( ullBytes / sdBLOCK_SIZE );
    }

    return 0UL;
}
/*-----------------------------------------------------------*/

static void prvCopy4( uint32_t * pulTo,
                      const uint32_t * pulFrom )
{
    for( uint32_t i = 0; i < 4UL; i++ )
    {
        pulTo[ i ] = pulFrom[ i ];
    }
}
/*-----------------------------------------------------------*/

int32_t lSDInit( SDCardInfo_t * pxInfo )
{
    uint64_t ullDeadline;
    uint32_t ulOCRArgument;
    uint32_t ulResponse[ 4 ] = { 0 };
    int32_t lResult;
    uint32_t i;

    pxCard = NULL;
    xCardStore = ( SDCardInfo_t ) { 0 };

    lResult = lSDHostStart();

    if( lResult != 0 )
    {
        goto done;
    }

    xCardStore.ulClockHz = ulSDHostSetClock( sdINIT_HZ );

    /* CMD0: go idle. */
    ( void ) prvCommand( 0UL, 0UL, sdhostRESPONSE_NONE, ulResponse );
    vClockDelayUs( 2000UL );

    /* CMD8: SD 2.0 cards echo the check pattern. */
    if( ( prvCommand( 8UL, sdCMD8_ARG, sdhostRESPONSE_R1, ulResponse ) == 0 ) && ( ( ulResponse[ 0 ] & 0xFFFUL ) == sdCMD8_ARG ) )
    {
        xCardStore.ucVersion2 = 1U;
    }

    /* ACMD41 until the card finishes powering up (up to 1 s). */
    ulOCRArgument = sdOCR_3V2_3V4 | ( ( xCardStore.ucVersion2 != 0U ) ? sdOCR_HCS : 0UL );
    ullDeadline = ullClockNowUs() + 1000000ULL;

    for( ; ; )
    {
        lResult = prvAppCommand( 41UL, ulOCRArgument, sdhostRESPONSE_R3, ulResponse );

        if( lResult != 0 )
        {
            goto done;
        }

        xCardStore.ulOCR = ulResponse[ 0 ];

        if( ( xCardStore.ulOCR & sdOCR_BUSY_DONE ) != 0UL )
        {
            break;
        }

        if( ullClockNowUs() > ullDeadline )
        {
            lResult = sdERR_TIMEOUT;
            goto done;
        }

        vClockDelayUs( 10000UL );
    }

    xCardStore.ucHighCapacity = ( ( xCardStore.ulOCR & sdOCR_CCS ) != 0UL ) ? 1U : 0U;

    /* CMD2: CID. */
    lResult = prvCommand( 2UL, 0UL, sdhostRESPONSE_R2, ulResponse );

    if( lResult != 0 )
    {
        goto done;
    }

    prvCopy4( xCardStore.ulCID, ulResponse );

    /* CMD3: relative card address. */
    lResult = prvCommand( 3UL, 0UL, sdhostRESPONSE_R1, ulResponse );

    if( lResult != 0 )
    {
        goto done;
    }

    xCardStore.usRCA = ( uint16_t ) ( ulResponse[ 0 ] >> 16 );

    /* CMD9: CSD, for the capacity. */
    lResult = prvCommand( 9UL, ( uint32_t ) xCardStore.usRCA << 16, sdhostRESPONSE_R2, ulResponse );

    if( lResult != 0 )
    {
        goto done;
    }

    prvCopy4( xCardStore.ulCSD, ulResponse );
    xCardStore.ulBlockCount = prvBlockCountFromCSD( xCardStore.ulCSD );

    if( xCardStore.ulBlockCount == 0UL )
    {
        lResult = sdERR_UNSUPPORTED;
        goto done;
    }

    /* CMD7: select the card (to the transfer state). */
    lResult = prvCommand( 7UL, ( uint32_t ) xCardStore.usRCA << 16, sdhostRESPONSE_R1B, ulResponse );

    if( lResult == 0 )
    {
        lResult = prvWaitTransferState( 100000UL );
    }

    /* CMD16: 512-byte blocks (fixed on high-capacity cards). */
    if( lResult == 0 )
    {
        lResult = prvCommand( 16UL, sdBLOCK_SIZE, sdhostRESPONSE_R1, ulResponse );
    }

    if( lResult == 0 )
    {
        xCardStore.ulClockHz = ulSDHostSetClock( sdDATA_HZ );
        pxCard = &xCardStore;
    }

done:

    for( i = 0; i < sizeof( SDCardInfo_t ); i++ )
    {
        ( ( uint8_t * ) pxInfo )[ i ] = ( ( const uint8_t * ) &xCardStore )[ i ];
    }

    return lResult;
}
/*-----------------------------------------------------------*/

static uint32_t prvAddress( uint32_t ulBlock )
{
    return ( pxCard->ucHighCapacity != 0U ) ? ulBlock : ( ulBlock * sdBLOCK_SIZE );
}
/*-----------------------------------------------------------*/

int32_t lSDReadBlock( uint32_t ulBlock,
                      void * pvBuffer )
{
    if( pxCard == NULL )
    {
        return sdERR_STATE;
    }

    return lSDHostReadBlock( 17UL, prvAddress( ulBlock ), pvBuffer );
}
/*-----------------------------------------------------------*/

int32_t lSDWriteBlock( uint32_t ulBlock,
                       const void * pvBuffer )
{
    if( pxCard == NULL )
    {
        return sdERR_STATE;
    }

    const int32_t lResult = lSDHostWriteBlock( 24UL, prvAddress( ulBlock ), pvBuffer );

    /* The card is busy (D0 low) while it programs the block. */
    return ( lResult == 0 ) ? prvWaitTransferState( sdPROGRAM_TIMEOUT_US ) : lResult;
}
/*-----------------------------------------------------------*/

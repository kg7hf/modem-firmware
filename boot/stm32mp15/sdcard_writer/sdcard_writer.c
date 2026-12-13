/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * SD card writer: run by the debugger on the DK1 (engineering boot), it
 * writes the firmware's boot image to the microSD card in the board's own
 * slot, so no card reader is needed.
 *
 * It writes the same layout as boot/stm32mp15/tools/make_sdcard.py: a GPT with "fsbl1"
 * (LBA 34-545) and "fsbl2" (LBA 546-1057), each holding stage 1
 * (ca7_fsbl.stm32), "ssbl" (LBA 1058-17441) holding stage 2
 * (ca7_core0_ddr.stage2), "config" (LBA 17442-19489) for the M4's saved
 * settings, which it does not write (so they survive a rewrite), and "m4"
 * (LBA 19490-21537) holding the M4 image (cm4.m4img), then "data" (from
 * LBA 32768, 16 MiB, to the card's last usable LBA): a FAT32 volume for the
 * firmware's files (the settings file, common/src/storage_sd.cpp), formatted
 * here unless it already holds a FAT32 volume of that size (so a rewrite
 * keeps its files). The backup GPT is at the real end of the card.
 *
 * Built as sdcard_writer_ddr, with the three images in it.  It runs from DDR, so
 * stage 1 must have brought the DDR up first (it then waits for a debugger
 * when the card has no stage 2), and stage 2's size is not limited by
 * SYSRAM.
 *
 * Safety: by default it is a dry run.  It initialises the card and prints
 * its identity, capacity and current partition table, and writes nothing.
 * It writes only if the debugger has set ulWriterArm to sdwARM_MAGIC after
 * loading and before resuming:
 *     load
 *     set var ulWriterArm = 0x57524954
 *     detach
 * The result is printed on the console and left in xWriterStatus for gdb.
 */

#include <stddef.h>
#include <stdint.h>

#include "stm32mp1xx.h"
#include "board.h"
#include "clock.h"
#include "console.h"
#include "led.h"
#include "storage/sd_card.h"

#define sdwARM_MAGIC          0x57524954UL   /* "WRIT" */

#define sdwSECTOR             512UL
#define sdwENTRY_COUNT        128UL
#define sdwENTRY_SIZE         128UL
#define sdwENTRIES_SECTORS    ( ( sdwENTRY_COUNT * sdwENTRY_SIZE ) / sdwSECTOR )   /* 32 */
#define sdwFIRST_USABLE       ( 2UL + sdwENTRIES_SECTORS )                         /* 34 */
#define sdwFSBL1_FIRST        34UL
#define sdwFSBL1_LAST         545UL
#define sdwFSBL2_FIRST        546UL
#define sdwFSBL2_LAST         1057UL
#define sdwFSBL_MAX_BYTES     ( ( sdwFSBL1_LAST - sdwFSBL1_FIRST + 1UL ) * sdwSECTOR )

extern const uint8_t ucFsblImage[];
extern const uint8_t ucFsblImageEnd[];

#include "stage2_image.h"
#include "m4_image.h"

#define sdwSSBL_FIRST         ssblFIRST_LBA
#define sdwSSBL_LAST          ( ssblFIRST_LBA + ssblPARTITION_LBAS - 1UL )
#define sdwSSBL_MAX_BYTES     ( ssblPARTITION_LBAS * sdwSECTOR )
#define sdwCONFIG_FIRST       settingsFIRST_LBA
#define sdwCONFIG_LAST        ( settingsFIRST_LBA + settingsPARTITION_LBAS - 1UL )
#define sdwM4_FIRST           m4imgFIRST_LBA
#define sdwM4_LAST            ( m4imgFIRST_LBA + m4imgPARTITION_LBAS - 1UL )
#define sdwM4_MAX_BYTES       ( m4imgPARTITION_LBAS * sdwSECTOR )
#define sdwDATA_FIRST         32768UL      /* 16 MiB: past everything above */
#define sdwPARTITIONS         6UL

extern const uint8_t ucSsblImage[];
extern const uint8_t ucSsblImageEnd[];
extern const uint8_t ucM4Image[];
extern const uint8_t ucM4ImageEnd[];

/* Set from gdb to allow writing, after "load" and before the writer runs.
 * It is placed in .data, which "load" initialises and the start-up code
 * leaves alone, so every load starts disarmed and gdb can arm it with
 *     set var ulWriterArm = 0x57524954
 * (a .bss variable would be zeroed by Reset_Handler). */
__attribute__( ( section( ".data.writer_arm" ) ) ) volatile uint32_t ulWriterArm = 0UL;

/* Result for gdb: lStage is the step reached, lResult the last error. */
typedef struct
{
    int32_t lStage;
    int32_t lResult;
    uint32_t ulCardBlocks;
    uint32_t ulBlocksWritten;
    uint32_t ulBlocksVerified;
    uint32_t ulDone;        /* 1 dry run finished, 2 written and verified, 0xE error. */
} WriterStatus_t;

volatile WriterStatus_t xWriterStatus;

static SDCardInfo_t xCard;
static uint8_t ucSector[ sdwSECTOR ] __attribute__( ( aligned( 4 ) ) );
static uint8_t ucCheck[ sdwSECTOR ] __attribute__( ( aligned( 4 ) ) );
static uint8_t ucEntries[ sdwENTRIES_SECTORS * sdwSECTOR ] __attribute__( ( aligned( 4 ) ) );
static uint8_t ucZero[ sdwSECTOR ] __attribute__( ( aligned( 4 ) ) );

/* Partition type "Linux filesystem data", 0FC63DAF-8483-4772-8E79-3D69D8477DE4,
 * in GPT (mixed-endian) byte order, as ST's card images use. */
static const uint8_t ucTypeLinuxData[ 16 ] =
{
    0xAF, 0x3D, 0xC6, 0x0F, 0x83, 0x84, 0x72, 0x47, 0x8E, 0x79, 0x3D, 0x69, 0xD8, 0x47, 0x7D, 0xE4
};


/* Partition type "Microsoft basic data", EBD0A0A2-B9E5-4433-87C0-68B6B72699C7,
 * for "data": what FatFs and PCs look for on a FAT volume. */
static const uint8_t ucTypeBasicData[ 16 ] =
{
    0xA2, 0xA0, 0xD0, 0xEB, 0xE5, 0xB9, 0x33, 0x44, 0x87, 0xC0, 0x68, 0xB6, 0xB7, 0x26, 0x99, 0xC7
};

/*-----------------------------------------------------------*/

/* The startup code's vectors point at the FreeRTOS handlers.  The writer
 * runs with interrupts disabled and makes no SVC calls. */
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

static void prvPut16( uint8_t * p, uint16_t v )
{
    p[ 0 ] = ( uint8_t ) v;
    p[ 1 ] = ( uint8_t ) ( v >> 8 );
}

static void prvPut32( uint8_t * p, uint32_t v )
{
    prvPut16( p, ( uint16_t ) v );
    prvPut16( p + 2, ( uint16_t ) ( v >> 16 ) );
}

static void prvPut64( uint8_t * p, uint64_t v )
{
    prvPut32( p, ( uint32_t ) v );
    prvPut32( p + 4, ( uint32_t ) ( v >> 32 ) );
}

static uint32_t prvGet32( const uint8_t * p )
{
    return ( uint32_t ) p[ 0 ] | ( ( uint32_t ) p[ 1 ] << 8 ) | ( ( uint32_t ) p[ 2 ] << 16 ) | ( ( uint32_t ) p[ 3 ] << 24 );
}

static void prvZero( uint8_t * p, uint32_t n )
{
    while( n-- > 0UL )
    {
        *p++ = 0U;
    }
}

static void prvCopy( uint8_t * d, const uint8_t * s, uint32_t n )
{
    while( n-- > 0UL )
    {
        *d++ = *s++;
    }
}
/*-----------------------------------------------------------*/

/* CRC-32 (IEEE 802.3, reflected), as GPT uses. */
static uint32_t prvCRC32( const uint8_t * p, uint32_t n )
{
    uint32_t ulCRC = 0xFFFFFFFFUL;
    uint32_t i;

    while( n-- > 0UL )
    {
        ulCRC ^= *p++;

        for( i = 0; i < 8UL; i++ )
        {
            ulCRC = ( ulCRC >> 1 ) ^ ( 0xEDB88320UL & ( 0UL - ( ulCRC & 1UL ) ) );
        }
    }

    return ~ulCRC;
}
/*-----------------------------------------------------------*/

/* A version 4 (random) GUID from the generic timer; uniqueness is all GPT
 * needs here. */
static void prvMakeGUID( uint8_t * pucGUID,
                         uint32_t ulSalt )
{
    uint64_t ullState = __get_CNTPCT() ^ ( ( uint64_t ) ulSalt << 32 ) ^ 0x9E3779B97F4A7C15ULL;
    uint32_t i;

    for( i = 0; i < 16UL; i++ )
    {
        ullState = ( ullState * 6364136223846793005ULL ) + 1442695040888963407ULL;
        pucGUID[ i ] = ( uint8_t ) ( ullState >> 56 );
    }

    pucGUID[ 7 ] = ( uint8_t ) ( ( pucGUID[ 7 ] & 0x0FU ) | 0x40U );   /* Version 4. */
    pucGUID[ 8 ] = ( uint8_t ) ( ( pucGUID[ 8 ] & 0x3FU ) | 0x80U );   /* RFC 4122 variant. */
}
/*-----------------------------------------------------------*/

static void prvReportCard( void )
{
    char pcName[ 6 ];
    uint32_t ulMB = xCard.ulBlockCount / 2048UL;

    /* CID[127:96] = RESP1: MID, OID, first name byte; RESP2: name bytes 2-5. */
    pcName[ 0 ] = ( char ) ( xCard.ulCID[ 0 ] & 0xFFUL );
    pcName[ 1 ] = ( char ) ( xCard.ulCID[ 1 ] >> 24 );
    pcName[ 2 ] = ( char ) ( ( xCard.ulCID[ 1 ] >> 16 ) & 0xFFUL );
    pcName[ 3 ] = ( char ) ( ( xCard.ulCID[ 1 ] >> 8 ) & 0xFFUL );
    pcName[ 4 ] = ( char ) ( xCard.ulCID[ 1 ] & 0xFFUL );
    pcName[ 5 ] = '\0';

    vConsolePrintf( "  Card    %s %s, manufacturer 0x%02x, OEM '%c%c', product '%s'\r\n",
                    ( xCard.ucVersion2 != 0U ) ? "SD 2.0+" : "SD 1.x",
                    ( xCard.ucHighCapacity != 0U ) ? "high capacity" : "standard capacity",
                    ( unsigned ) ( xCard.ulCID[ 0 ] >> 24 ),
                    ( int ) ( ( xCard.ulCID[ 0 ] >> 16 ) & 0xFFUL ), ( int ) ( ( xCard.ulCID[ 0 ] >> 8 ) & 0xFFUL ),
                    pcName );
    vConsolePrintf( "  Size    %u blocks = %u MB (%u.%u GB)   OCR 0x%08x   RCA 0x%04x   SD clock %u Hz\r\n",
                    ( unsigned ) xCard.ulBlockCount, ( unsigned ) ulMB,
                    ( unsigned ) ( ulMB / 1024UL ), ( unsigned ) ( ( ( ulMB % 1024UL ) * 10UL ) / 1024UL ),
                    ( unsigned ) xCard.ulOCR, ( unsigned ) xCard.usRCA, ( unsigned ) xCard.ulClockHz );
}
/*-----------------------------------------------------------*/

/* Print the card's current partition table (MBR, and GPT names if any). */
static int32_t prvReportPartitions( void )
{
    uint32_t i;
    uint32_t ulEntries;
    int32_t lResult = lSDReadBlock( 0UL, ucSector );

    if( lResult != 0 )
    {
        return lResult;
    }

    if( ( ucSector[ 510 ] != 0x55U ) || ( ucSector[ 511 ] != 0xAAU ) )
    {
        vConsolePrintf( "  Now     no partition table in LBA 0\r\n" );
        return 0;
    }

    vConsolePrintf( "  Now     MBR partitions:\r\n" );

    for( i = 0; i < 4UL; i++ )
    {
        const uint8_t * e = &ucSector[ 446UL + ( i * 16UL ) ];

        if( e[ 4 ] != 0U )
        {
            vConsolePrintf( "            %u: type 0x%02x  start %u  sectors %u (%u MB)\r\n", ( unsigned ) ( i + 1UL ),
                            ( unsigned ) e[ 4 ], ( unsigned ) prvGet32( &e[ 8 ] ), ( unsigned ) prvGet32( &e[ 12 ] ),
                            ( unsigned ) ( prvGet32( &e[ 12 ] ) / 2048UL ) );
        }
    }

    if( ucSector[ 450 ] != 0xEEU )
    {
        return 0;
    }

    lResult = lSDReadBlock( 1UL, ucSector );

    if( ( lResult != 0 ) || ( prvGet32( ucSector ) != 0x20494645UL ) )   /* "EFI " */
    {
        vConsolePrintf( "  Now     protective MBR but no GPT header\r\n" );
        return lResult;
    }

    vConsolePrintf( "  Now     GPT partitions:\r\n" );
    ulEntries = prvGet32( &ucSector[ 80 ] );

    for( i = 0; ( i < ulEntries ) && ( i < 16UL ); i++ )
    {
        const uint8_t * e;
        uint32_t c;

        if( ( i % 4UL ) == 0UL )
        {
            lResult = lSDReadBlock( 2UL + ( i / 4UL ), ucCheck );

            if( lResult != 0 )
            {
                return lResult;
            }
        }

        e = &ucCheck[ ( i % 4UL ) * sdwENTRY_SIZE ];

        if( ( prvGet32( e ) | prvGet32( e + 4 ) | prvGet32( e + 8 ) | prvGet32( e + 12 ) ) == 0UL )
        {
            continue;   /* Unused entry. */
        }

        vConsolePrintf( "            %u: '", ( unsigned ) ( i + 1UL ) );

        for( c = 0; ( c < 36UL ) && ( e[ 56UL + ( c * 2UL ) ] != 0U ); c++ )
        {
            vConsolePutChar( ( char ) e[ 56UL + ( c * 2UL ) ] );
        }

        vConsolePrintf( "'  LBA %u-%u\r\n", ( unsigned ) prvGet32( e + 32 ), ( unsigned ) prvGet32( e + 40 ) );
    }

    return 0;
}
/*-----------------------------------------------------------*/

/* The writer is loaded over a running image, which may have started the A7's
 * watchdog (IWDG1): a started IWDG cannot be stopped, so refresh it here, per
 * block, well inside its 2 s timeout.  Only when its bus clock is on (it is,
 * if the image started it): a write to an unclocked peripheral can fault.  The
 * M4's watchdog stopped when the debugger held the M4 (a7_prepare_load). */
static void prvFeedWatchdog( void )
{
    if( ( RCC->MP_APB5ENSETR & RCC_MP_APB5ENSETR_IWDG1APBEN ) != 0UL )
    {
        IWDG1->KR = 0xAAAAUL;
    }
}
/*-----------------------------------------------------------*/

static int32_t prvWrite( uint32_t ulBlock,
                         const uint8_t * pucData )
{
    prvFeedWatchdog();
    int32_t lResult = lSDWriteBlock( ulBlock, pucData );

    if( lResult == 0 )
    {
        xWriterStatus.ulBlocksWritten++;
    }
    else
    {
        vConsolePrintf( "  write of LBA %u failed (%d)\r\n", ( unsigned ) ulBlock, ( int ) lResult );
    }

    return lResult;
}
/*-----------------------------------------------------------*/

static int32_t prvVerify( uint32_t ulBlock,
                          const uint8_t * pucExpected )
{
    uint32_t i;

    prvFeedWatchdog();
    int32_t lResult = lSDReadBlock( ulBlock, ucCheck );

    if( lResult != 0 )
    {
        vConsolePrintf( "  read-back of LBA %u failed (%d)\r\n", ( unsigned ) ulBlock, ( int ) lResult );
        return lResult;
    }

    for( i = 0; i < sdwSECTOR; i++ )
    {
        if( ucCheck[ i ] != pucExpected[ i ] )
        {
            vConsolePrintf( "  read-back of LBA %u differs at byte %u\r\n", ( unsigned ) ulBlock, ( unsigned ) i );
            return sdERR_DATA;
        }
    }

    xWriterStatus.ulBlocksVerified++;
    return 0;
}
/*-----------------------------------------------------------*/

/* Sector ulIndex of an image, zero-padded. */
static const uint8_t * prvImageSector( const uint8_t * pucImage,
                                       uint32_t ulIndex,
                                       uint32_t ulLength )
{
    uint32_t ulOffset = ulIndex * sdwSECTOR;
    uint32_t ulCount = ( ( ulLength - ulOffset ) < sdwSECTOR ) ? ( ulLength - ulOffset ) : sdwSECTOR;

    prvZero( ucSector, sdwSECTOR );
    prvCopy( ucSector, &pucImage[ ulOffset ], ulCount );
    return ucSector;
}

/* Write an image's sectors from ulBase, or (xVerify) read them back. */
static int32_t prvImageBlocks( const uint8_t * pucImage,
                               uint32_t ulLength,
                               uint32_t ulBase,
                               int xVerify );
/*-----------------------------------------------------------*/

/* "data": from sdwDATA_FIRST to the last usable LBA. */
static uint32_t prvDataLast( uint32_t ulTotal )
{
    return ulTotal - 1UL - sdwENTRIES_SECTORS - 1UL;
}

static void prvBuildEntries( const uint8_t * pucDiskGUID,
                             uint32_t ulTotal )
{
    static const char * const pcNames[ sdwPARTITIONS ] = { "fsbl1", "fsbl2", "ssbl", "config", "m4", "data" };
    const uint32_t ulFirst[ sdwPARTITIONS ] = { sdwFSBL1_FIRST, sdwFSBL2_FIRST, sdwSSBL_FIRST, sdwCONFIG_FIRST, sdwM4_FIRST, sdwDATA_FIRST };
    const uint32_t ulLast[ sdwPARTITIONS ] = { sdwFSBL1_LAST, sdwFSBL2_LAST, sdwSSBL_LAST, sdwCONFIG_LAST, sdwM4_LAST, prvDataLast( ulTotal ) };
    uint32_t i, c;

    prvZero( ucEntries, sizeof( ucEntries ) );

    for( i = 0; i < sdwPARTITIONS; i++ )
    {
        uint8_t * e = &ucEntries[ i * sdwENTRY_SIZE ];

        prvCopy( e, ( i == ( sdwPARTITIONS - 1UL ) ) ? ucTypeBasicData : ucTypeLinuxData, 16UL );
        prvMakeGUID( e + 16, prvGet32( pucDiskGUID ) + i + 1UL );
        prvPut64( e + 32, ulFirst[ i ] );
        prvPut64( e + 40, ulLast[ i ] );

        for( c = 0; pcNames[ i ][ c ] != '\0'; c++ )
        {
            prvPut16( e + 56 + ( c * 2UL ), ( uint16_t ) pcNames[ i ][ c ] );
        }
    }
}
/*-----------------------------------------------------------*/

static void prvBuildHeader( uint8_t * pucOut,
                            uint32_t ulTotal,
                            const uint8_t * pucDiskGUID,
                            int xBackup )
{
    uint32_t ulLast = ulTotal - 1UL;

    prvZero( pucOut, sdwSECTOR );
    prvCopy( pucOut, ( const uint8_t * ) "EFI PART", 8UL );
    prvPut32( pucOut + 8, 0x00010000UL );                                   /* Revision 1.0. */
    prvPut32( pucOut + 12, 92UL );                                          /* Header size. */
    prvPut64( pucOut + 24, xBackup ? ulLast : 1UL );                        /* This header. */
    prvPut64( pucOut + 32, xBackup ? 1UL : ulLast );                        /* The other one. */
    prvPut64( pucOut + 40, sdwFIRST_USABLE );
    prvPut64( pucOut + 48, ulLast - sdwENTRIES_SECTORS - 1UL );             /* Last usable. */
    prvCopy( pucOut + 56, pucDiskGUID, 16UL );
    prvPut64( pucOut + 72, xBackup ? ( ulLast - sdwENTRIES_SECTORS ) : 2UL );
    prvPut32( pucOut + 80, sdwENTRY_COUNT );
    prvPut32( pucOut + 84, sdwENTRY_SIZE );
    prvPut32( pucOut + 88, prvCRC32( ucEntries, sizeof( ucEntries ) ) );
    prvPut32( pucOut + 16, prvCRC32( pucOut, 92UL ) );                      /* Header CRC last. */
}
/*-----------------------------------------------------------*/

static void prvBuildMBR( uint8_t * pucOut,
                         uint32_t ulTotal )
{
    uint8_t * e = &pucOut[ 446 ];

    prvZero( pucOut, sdwSECTOR );
    e[ 1 ] = 0x00U;
    e[ 2 ] = 0x02U;
    e[ 3 ] = 0x00U;                     /* CHS of LBA 1. */
    e[ 4 ] = 0xEEU;                     /* GPT protective. */
    e[ 5 ] = 0xFFU;
    e[ 6 ] = 0xFFU;
    e[ 7 ] = 0xFFU;
    prvPut32( &e[ 8 ], 1UL );
    prvPut32( &e[ 12 ], ulTotal - 1UL );
    pucOut[ 510 ] = 0x55U;
    pucOut[ 511 ] = 0xAAU;
}
/*-----------------------------------------------------------*/

static int32_t prvImageBlocks( const uint8_t * pucImage,
                               uint32_t ulLength,
                               uint32_t ulBase,
                               int xVerify )
{
    const uint32_t ulSectors = ( ulLength + sdwSECTOR - 1UL ) / sdwSECTOR;
    int32_t lResult;

    for( uint32_t i = 0; i < ulSectors; i++ )
    {
        const uint8_t * pucData = prvImageSector( pucImage, i, ulLength );

        lResult = ( xVerify != 0 ) ? prvVerify( ulBase + i, pucData ) : prvWrite( ulBase + i, pucData );

        if( lResult != 0 )
        {
            return lResult;
        }
    }

    return 0;
}
/*-----------------------------------------------------------*/

/* A FAT32 volume on "data" (Microsoft's FAT specification: 32 reserved
 * sectors, two FATs, the root directory in cluster 2, the cluster size from
 * the volume size), unless it already holds a FAT32 volume of this size. */
static int32_t prvFormatData( uint32_t ulFirst,
                              uint32_t ulCount )
{
    const uint32_t ulReserved = 32UL;
    const uint64_t ullBytes = ( uint64_t ) ulCount * sdwSECTOR;
    const uint32_t ulPerCluster = ( ullBytes <= ( 8ULL << 30 ) ) ? 8UL : ( ullBytes <= ( 16ULL << 30 ) ) ? 16UL : ( ullBytes <= ( 32ULL << 30 ) ) ? 32UL : 64UL;
    const uint32_t ulTmp2 = ( ( 256UL * ulPerCluster ) + 2UL ) / 2UL;
    const uint32_t ulFatSectors = ( ( ulCount - ulReserved ) + ulTmp2 - 1UL ) / ulTmp2;
    const uint32_t ulDataFirst = ulFirst + ulReserved + ( 2UL * ulFatSectors );
    const uint32_t ulClusters = ( ulCount - ulReserved - ( 2UL * ulFatSectors ) ) / ulPerCluster;
    uint8_t ucBoot[ sdwSECTOR ] __attribute__( ( aligned( 4 ) ) );
    uint8_t ucInfo[ sdwSECTOR ] __attribute__( ( aligned( 4 ) ) );
    uint8_t ucFat[ sdwSECTOR ] __attribute__( ( aligned( 4 ) ) );
    int32_t lResult;

    /* Already a FAT32 volume of this size: keep it (and its files). */
    if( ( lResult = lSDReadBlock( ulFirst, ucCheck ) ) != 0 )
    {
        return lResult;
    }

    if( ( ucCheck[ 510 ] == 0x55U ) && ( ucCheck[ 511 ] == 0xAAU ) && ( prvGet32( &ucCheck[ 82 ] ) == 0x33544146UL ) && /* "FAT3" */
        ( prvGet32( &ucCheck[ 32 ] ) == ulCount ) )
    {
        vConsolePrintf( "  data    already a FAT32 volume of %u MB: left as it is\r\n", ( unsigned ) ( ulCount / 2048UL ) );
        return 0;
    }

    if( ulClusters < 65525UL )
    {
        vConsolePrintf( "  data    too small for FAT32 (%u clusters): not formatted\r\n", ( unsigned ) ulClusters );
        return 0;
    }

    vConsolePrintf( "  data    formatting FAT32: %u MB, %u KiB clusters, %u sectors per FAT ...\r\n", ( unsigned ) ( ulCount / 2048UL ),
                    ( unsigned ) ( ulPerCluster / 2UL ), ( unsigned ) ulFatSectors );

    prvZero( ucBoot, sdwSECTOR );
    ucBoot[ 0 ] = 0xEBU;
    ucBoot[ 1 ] = 0x58U;
    ucBoot[ 2 ] = 0x90U;
    prvCopy( &ucBoot[ 3 ], ( const uint8_t * ) "MSWIN4.1", 8UL );
    prvPut16( &ucBoot[ 11 ], ( uint16_t ) sdwSECTOR );
    ucBoot[ 13 ] = ( uint8_t ) ulPerCluster;
    prvPut16( &ucBoot[ 14 ], ( uint16_t ) ulReserved );
    ucBoot[ 16 ] = 2U;                                    /* FATs */
    ucBoot[ 21 ] = 0xF8U;                                 /* media: fixed */
    prvPut16( &ucBoot[ 24 ], 63U );                       /* sectors per track (unused) */
    prvPut16( &ucBoot[ 26 ], 255U );                      /* heads (unused) */
    prvPut32( &ucBoot[ 28 ], ulFirst );                   /* hidden sectors */
    prvPut32( &ucBoot[ 32 ], ulCount );
    prvPut32( &ucBoot[ 36 ], ulFatSectors );
    prvPut32( &ucBoot[ 44 ], 2UL );                       /* root directory cluster */
    prvPut16( &ucBoot[ 48 ], 1U );                        /* FSInfo sector */
    prvPut16( &ucBoot[ 50 ], 6U );                        /* backup boot sector */
    ucBoot[ 64 ] = 0x80U;
    ucBoot[ 66 ] = 0x29U;
    prvPut32( &ucBoot[ 67 ], ( uint32_t ) __get_CNTPCT() );   /* volume ID */
    prvCopy( &ucBoot[ 71 ], ( const uint8_t * ) "MODEM DATA ", 11UL );
    prvCopy( &ucBoot[ 82 ], ( const uint8_t * ) "FAT32   ", 8UL );
    ucBoot[ 510 ] = 0x55U;
    ucBoot[ 511 ] = 0xAAU;

    prvZero( ucInfo, sdwSECTOR );
    prvPut32( &ucInfo[ 0 ], 0x41615252UL );
    prvPut32( &ucInfo[ 484 ], 0x61417272UL );
    prvPut32( &ucInfo[ 488 ], ulClusters - 1UL );         /* free clusters (all but the root's) */
    prvPut32( &ucInfo[ 492 ], 3UL );                      /* next free */
    prvPut32( &ucInfo[ 508 ], 0xAA550000UL );

    prvZero( ucFat, sdwSECTOR );
    prvPut32( &ucFat[ 0 ], 0x0FFFFFF8UL );
    prvPut32( &ucFat[ 4 ], 0x0FFFFFFFUL );
    prvPut32( &ucFat[ 8 ], 0x0FFFFFFFUL );                /* the root directory: one cluster */

    /* The boot sector last, so a card cut short is not taken for a volume. */
    for( uint32_t s = 1UL; s < ulReserved; s++ )
    {
        const uint8_t * pucData = ( s == 1UL || s == 7UL ) ? ucInfo : ( s == 6UL ) ? ucBoot : ucZero;

        if( ( lResult = prvWrite( ulFirst + s, pucData ) ) != 0 )
        {
            return lResult;
        }
    }

    for( uint32_t f = 0; f < 2UL; f++ )
    {
        for( uint32_t s = 0; s < ulFatSectors; s++ )
        {
            if( ( lResult = prvWrite( ulFirst + ulReserved + ( f * ulFatSectors ) + s, ( s == 0UL ) ? ucFat : ucZero ) ) != 0 )
            {
                return lResult;
            }

            if( ( s % 4096UL ) == 4095UL )
            {
                vConsolePrintf( "  data    FAT %u: %u of %u sectors\r\n", ( unsigned ) ( f + 1UL ), ( unsigned ) ( s + 1UL ), ( unsigned ) ulFatSectors );
            }
        }
    }

    for( uint32_t s = 0; s < ulPerCluster; s++ )
    {
        if( ( lResult = prvWrite( ulDataFirst + s, ucZero ) ) != 0 )
        {
            return lResult;
        }
    }

    if( ( ( lResult = prvWrite( ulFirst, ucBoot ) ) != 0 ) || ( ( lResult = prvVerify( ulFirst, ucBoot ) ) != 0 ) ||
        ( ( lResult = prvVerify( ulFirst + 1UL, ucInfo ) ) != 0 ) || ( ( lResult = prvVerify( ulFirst + ulReserved, ucFat ) ) != 0 ) )
    {
        return lResult;
    }

    vConsolePrintf( "  data    FAT32 volume made: %u clusters\r\n", ( unsigned ) ulClusters );
    return 0;
}
/*-----------------------------------------------------------*/

static int32_t prvWriteCard( void )
{
    uint32_t ulLength = ( uint32_t ) ( ucFsblImageEnd - ucFsblImage );
    uint32_t ulTotal = xCard.ulBlockCount;
    uint8_t ucDiskGUID[ 16 ];
    uint8_t ucHeader[ sdwSECTOR ] __attribute__( ( aligned( 4 ) ) );
    uint8_t ucMBR[ sdwSECTOR ] __attribute__( ( aligned( 4 ) ) );
    uint32_t i, p;
    int32_t lResult;

    prvMakeGUID( ucDiskGUID, ulTotal );
    prvBuildEntries( ucDiskGUID, ulTotal );

    /* 1. Primary partition entries. */
    xWriterStatus.lStage = 10;

    for( i = 0; i < sdwENTRIES_SECTORS; i++ )
    {
        if( ( lResult = prvWrite( 2UL + i, &ucEntries[ i * sdwSECTOR ] ) ) != 0 )
        {
            return lResult;
        }
    }

    /* 2. The boot image into fsbl1 and fsbl2. */
    xWriterStatus.lStage = 11;

    for( p = 0; p < 2UL; p++ )
    {
        if( ( lResult = prvImageBlocks( ucFsblImage, ulLength, ( p == 0UL ) ? sdwFSBL1_FIRST : sdwFSBL2_FIRST, 0 ) ) != 0 )
        {
            return lResult;
        }
    }

    /* 2b. Stage 2 into ssbl. */
    xWriterStatus.lStage = 15;

    if( ( lResult = prvImageBlocks( ucSsblImage, ( uint32_t ) ( ucSsblImageEnd - ucSsblImage ), sdwSSBL_FIRST, 0 ) ) != 0 )
    {
        return lResult;
    }

    /* 2c. The M4 image into m4. */
    xWriterStatus.lStage = 16;

    if( ( lResult = prvImageBlocks( ucM4Image, ( uint32_t ) ( ucM4ImageEnd - ucM4Image ), sdwM4_FIRST, 0 ) ) != 0 )
    {
        return lResult;
    }

    /* 3. Backup entries and backup header at the end of the card. */
    xWriterStatus.lStage = 12;

    for( i = 0; i < sdwENTRIES_SECTORS; i++ )
    {
        if( ( lResult = prvWrite( ulTotal - 1UL - sdwENTRIES_SECTORS + i, &ucEntries[ i * sdwSECTOR ] ) ) != 0 )
        {
            return lResult;
        }
    }

    prvBuildHeader( ucHeader, ulTotal, ucDiskGUID, 1 );

    if( ( lResult = prvWrite( ulTotal - 1UL, ucHeader ) ) != 0 )
    {
        return lResult;
    }

    /* 4. Primary header and protective MBR last: until these are written the
     * card does not look like a valid GPT disk. */
    xWriterStatus.lStage = 13;
    prvBuildHeader( ucHeader, ulTotal, ucDiskGUID, 0 );
    prvBuildMBR( ucMBR, ulTotal );

    if( ( ( lResult = prvWrite( 1UL, ucHeader ) ) != 0 ) || ( ( lResult = prvWrite( 0UL, ucMBR ) ) != 0 ) )
    {
        return lResult;
    }

    /* 5. Read everything that matters back. */
    xWriterStatus.lStage = 14;

    if( ( ( lResult = prvVerify( 0UL, ucMBR ) ) != 0 ) || ( ( lResult = prvVerify( 1UL, ucHeader ) ) != 0 ) )
    {
        return lResult;
    }

    for( i = 0; i < sdwENTRIES_SECTORS; i++ )
    {
        if( ( lResult = prvVerify( 2UL + i, &ucEntries[ i * sdwSECTOR ] ) ) != 0 )
        {
            return lResult;
        }
    }

    for( p = 0; p < 2UL; p++ )
    {
        if( ( lResult = prvImageBlocks( ucFsblImage, ulLength, ( p == 0UL ) ? sdwFSBL1_FIRST : sdwFSBL2_FIRST, 1 ) ) != 0 )
        {
            return lResult;
        }
    }

    if( ( lResult = prvImageBlocks( ucSsblImage, ( uint32_t ) ( ucSsblImageEnd - ucSsblImage ), sdwSSBL_FIRST, 1 ) ) != 0 )
    {
        return lResult;
    }

    if( ( lResult = prvImageBlocks( ucM4Image, ( uint32_t ) ( ucM4ImageEnd - ucM4Image ), sdwM4_FIRST, 1 ) ) != 0 )
    {
        return lResult;
    }

    prvBuildHeader( ucHeader, ulTotal, ucDiskGUID, 1 );

    if( ( lResult = prvVerify( ulTotal - 1UL, ucHeader ) ) != 0 )
    {
        return lResult;
    }

    /* 6. The data partition's FAT32 volume. */
    xWriterStatus.lStage = 17;
    return prvFormatData( sdwDATA_FIRST, prvDataLast( ulTotal ) - sdwDATA_FIRST + 1UL );
}
/*-----------------------------------------------------------*/

int main( void )
{
    uint32_t ulLength = ( uint32_t ) ( ucFsblImageEnd - ucFsblImage );
    int32_t lResult;

    vConsoleInit( boardCONSOLE_BAUD_RATE );
    vLEDInit();
    ( void ) SystemClock_Config();

    xWriterStatus.lStage = 1;
    vConsolePrintf( "\r\n\r\nSD card writer, two-stage boot (DK1 SDMMC1, running from DDR)\r\n" );
    vConsolePrintf( "  Image   %u bytes, header '%c%c%c', %s\r\n", ( unsigned ) ulLength,
                    ucFsblImage[ 0 ], ucFsblImage[ 1 ], ucFsblImage[ 2 ],
                    ( ulWriterArm == sdwARM_MAGIC ) ? "ARMED: will write" : "dry run: will not write" );

    if( ( prvGet32( ucFsblImage ) != 0x324D5453UL ) || ( ulLength > sdwFSBL_MAX_BYTES ) )
    {
        vConsolePrintf( "  Image is not a valid .stm32 file, or too large; stopping\r\n" );
        xWriterStatus.lResult = sdERR_UNSUPPORTED;
        xWriterStatus.ulDone = 0xEUL;
        goto stop;
    }

    {
        const uint32_t ulSsblLength = ( uint32_t ) ( ucSsblImageEnd - ucSsblImage );

        vConsolePrintf( "  Stage 2 %u bytes, header magic 0x%08x, for ssbl (LBA %u-%u)\r\n", ( unsigned ) ulSsblLength,
                        ( unsigned ) prvGet32( ucSsblImage ), ( unsigned ) sdwSSBL_FIRST, ( unsigned ) sdwSSBL_LAST );

        if( ( prvGet32( ucSsblImage ) != ssblMAGIC ) || ( ulSsblLength > sdwSSBL_MAX_BYTES ) )
        {
            vConsolePrintf( "  Stage 2 image is not valid, or too large; stopping\r\n" );
            xWriterStatus.lResult = sdERR_UNSUPPORTED;
            xWriterStatus.ulDone = 0xEUL;
            goto stop;
        }
    }

    {
        const uint32_t ulM4Length = ( uint32_t ) ( ucM4ImageEnd - ucM4Image );

        vConsolePrintf( "  M4      %u bytes, header magic 0x%08x, for m4 (LBA %u-%u)\r\n", ( unsigned ) ulM4Length,
                        ( unsigned ) prvGet32( ucM4Image ), ( unsigned ) sdwM4_FIRST, ( unsigned ) sdwM4_LAST );

        if( ( prvGet32( ucM4Image ) != m4imgMAGIC ) || ( ulM4Length > sdwM4_MAX_BYTES ) )
        {
            vConsolePrintf( "  M4 image is not valid, or too large; stopping\r\n" );
            xWriterStatus.lResult = sdERR_UNSUPPORTED;
            xWriterStatus.ulDone = 0xEUL;
            goto stop;
        }
    }

    xWriterStatus.lStage = 2;
    prvFeedWatchdog();
    lResult = lSDInit( &xCard );
    xWriterStatus.ulCardBlocks = xCard.ulBlockCount;

    if( lResult != 0 )
    {
        vConsolePrintf( "  Card initialisation failed (%d); OCR 0x%08x\r\n", ( int ) lResult, ( unsigned ) xCard.ulOCR );
        xWriterStatus.lResult = lResult;
        xWriterStatus.ulDone = 0xEUL;
        goto stop;
    }

    prvReportCard();

    xWriterStatus.lStage = 3;
    lResult = prvReportPartitions();

    if( lResult != 0 )
    {
        vConsolePrintf( "  Reading the partition table failed (%d)\r\n", ( int ) lResult );
        xWriterStatus.lResult = lResult;
        xWriterStatus.ulDone = 0xEUL;
        goto stop;
    }

    if( ulWriterArm != sdwARM_MAGIC )
    {
        vConsolePrintf( "Dry run complete: nothing written.\r\n" );
        xWriterStatus.ulDone = 1UL;
        goto stop;
    }

    vConsolePrintf( "Writing GPT, fsbl1, fsbl2, ssbl, m4 and data ...\r\n" );
    lResult = prvWriteCard();
    xWriterStatus.lResult = lResult;

    if( lResult == 0 )
    {
        vConsolePrintf( "Done: %u blocks written, %u read back and verified.\r\n",
                        ( unsigned ) xWriterStatus.ulBlocksWritten, ( unsigned ) xWriterStatus.ulBlocksVerified );
        vConsolePrintf( "Set SW1 to SD boot (BOOT0 = ON, BOOT2 = ON) and power-cycle.\r\n" );
        xWriterStatus.ulDone = 2UL;
        vLEDSet( 1 );
    }
    else
    {
        vConsolePrintf( "FAILED at stage %d (%d)\r\n", ( int ) xWriterStatus.lStage, ( int ) lResult );
        xWriterStatus.ulDone = 0xEUL;
    }

stop:

    for( ; ; )
    {
        __WFI();
    }

    return 0;
}
/*-----------------------------------------------------------*/

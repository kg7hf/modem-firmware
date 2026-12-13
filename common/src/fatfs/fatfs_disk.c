/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * FatFs's disk interface (third_party/fatfs/diskio.h) on the SD card driver
 * (storage/sd_card.h): one drive, the card, 512-byte sectors. The card is
 * initialised by its owner (common/src/storage_sd.cpp) before FatFs mounts
 * it; this only reads and writes it.
 */

#include <stdint.h>

#include "ff.h"
#include "diskio.h"
#include "storage/sd_card.h"

static DSTATUS xStatus = STA_NOINIT;
static uint32_t ulBlockCount = 0U;

/* Called by the card's owner once lSDInit has succeeded. */
void vFatfsDiskReady( uint32_t ulBlocks )
{
    ulBlockCount = ulBlocks;
    xStatus = 0;
}

DSTATUS disk_status( BYTE pdrv )
{
    return ( pdrv == 0U ) ? xStatus : STA_NOINIT;
}

DSTATUS disk_initialize( BYTE pdrv )
{
    return disk_status( pdrv );
}

DRESULT disk_read( BYTE pdrv,
                   BYTE * buff,
                   LBA_t sector,
                   UINT count )
{
    if( ( pdrv != 0U ) || ( xStatus != 0U ) )
    {
        return RES_NOTRDY;
    }

    for( UINT i = 0; i < count; i++ )
    {
        if( lSDReadBlock( ( uint32_t ) sector + i, buff + ( i * sdBLOCK_SIZE ) ) != 0 )
        {
            return RES_ERROR;
        }
    }

    return RES_OK;
}

DRESULT disk_write( BYTE pdrv,
                    const BYTE * buff,
                    LBA_t sector,
                    UINT count )
{
    if( ( pdrv != 0U ) || ( xStatus != 0U ) )
    {
        return RES_NOTRDY;
    }

    for( UINT i = 0; i < count; i++ )
    {
        if( lSDWriteBlock( ( uint32_t ) sector + i, buff + ( i * sdBLOCK_SIZE ) ) != 0 )
        {
            return RES_ERROR;
        }
    }

    return RES_OK;
}

DRESULT disk_ioctl( BYTE pdrv,
                    BYTE cmd,
                    void * buff )
{
    if( ( pdrv != 0U ) || ( xStatus != 0U ) )
    {
        return RES_NOTRDY;
    }

    switch( cmd )
    {
        case CTRL_SYNC:          /* writes complete before lSDWriteBlock returns */
            return RES_OK;

        case GET_SECTOR_COUNT:
            *( LBA_t * ) buff = ulBlockCount;
            return RES_OK;

        case GET_SECTOR_SIZE:
            *( WORD * ) buff = ( WORD ) sdBLOCK_SIZE;
            return RES_OK;

        case GET_BLOCK_SIZE:
            *( DWORD * ) buff = 1U;
            return RES_OK;

        default:
            return RES_PARERR;
    }
}

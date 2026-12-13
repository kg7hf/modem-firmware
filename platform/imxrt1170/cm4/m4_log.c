/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * M4 log into the shared hand-off ring (see m4_handoff.h), as on the DK1
 * (platform/stm32mp15/cm4/src/m4_log.c, of which this is a copy).
 *
 * Formatting supports what the firmware uses: %s %c %d %u %x %X %p %%,
 * with an optional '0' flag and width, and ignores l/z/h length modifiers
 * (all 32 bits on the M4).  One line is formatted into a local
 * buffer, then copied into the ring with interrupts masked, so lines from
 * different tasks do not interleave.
 */

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

#include "chip.h"
#include "memory_map.h"
#include "m4_handoff.h"
#include "m4_log.h"

#define logLINE_MAX    160U

/*-----------------------------------------------------------*/

static void prvRingWrite( const char * pcText,
                          uint32_t ulLength )
{
    M4Handoff_t * pxHandoff = ( M4Handoff_t * ) mmSHARED_M4;
    uint32_t ulPrimask = __get_PRIMASK();
    uint32_t ulHead;
    uint32_t i;

    __disable_irq();
    ulHead = pxHandoff->log_head;

    if( ( ulHead - pxHandoff->log_tail ) + ulLength > m4hoLOG_SIZE )
    {
        pxHandoff->log_dropped += ulLength;
    }
    else
    {
        for( i = 0; i < ulLength; i++ )
        {
            pxHandoff->log[ ( ulHead + i ) & ( m4hoLOG_SIZE - 1UL ) ] = pcText[ i ];
        }

        /* Data before index: the A7 reads the index, then the bytes. */
        __DMB();
        pxHandoff->log_head = ulHead + ulLength;
    }

    __set_PRIMASK( ulPrimask );
}
/*-----------------------------------------------------------*/

static uint32_t prvFormatUnsigned( char * pcOut,
                                   uint32_t ulValue,
                                   uint32_t ulBase,
                                   int xUpper )
{
    static const char cLower[] = "0123456789abcdef";
    static const char cUpper[] = "0123456789ABCDEF";
    char cTemp[ 12 ];
    uint32_t ulCount = 0;
    uint32_t i;

    do
    {
        cTemp[ ulCount++ ] = ( xUpper != 0 ) ? cUpper[ ulValue % ulBase ] : cLower[ ulValue % ulBase ];
        ulValue /= ulBase;
    } while( ulValue != 0UL );

    for( i = 0; i < ulCount; i++ )
    {
        pcOut[ i ] = cTemp[ ulCount - 1U - i ];
    }

    return ulCount;
}
/*-----------------------------------------------------------*/

void vM4LogVPrintf( const char * pcFormat,
                    va_list xArgs )
{
    char cLine[ logLINE_MAX ];
    uint32_t ulLength = 0;

    while( ( *pcFormat != '\0' ) && ( ulLength < ( logLINE_MAX - 16U ) ) )
    {
        char cField[ 16 ];
        uint32_t ulFieldLength = 0;
        uint32_t ulWidth = 0;
        char cPad = ' ';
        const char * pcString = NULL;

        if( *pcFormat != '%' )
        {
            cLine[ ulLength++ ] = *pcFormat++;
            continue;
        }

        pcFormat++;

        if( *pcFormat == '0' )
        {
            cPad = '0';
            pcFormat++;
        }

        while( ( *pcFormat >= '0' ) && ( *pcFormat <= '9' ) )
        {
            ulWidth = ( ulWidth * 10U ) + ( uint32_t ) ( *pcFormat++ - '0' );
        }

        /* Length modifiers: int, long and size_t are all 32 bits here
         * (TinyUSB's logs use PRIu32/PRIX32, i.e. %lu/%lX, and %z). */
        while( ( *pcFormat == 'l' ) || ( *pcFormat == 'z' ) || ( *pcFormat == 'h' ) )
        {
            pcFormat++;
        }

        switch( *pcFormat )
        {
            case 's':
                pcString = va_arg( xArgs, const char * );
                pcString = ( pcString != NULL ) ? pcString : "(null)";
                break;

            case 'c':
                cField[ ulFieldLength++ ] = ( char ) va_arg( xArgs, int );
                break;

            case 'd':
            {
                int32_t lValue = va_arg( xArgs, int32_t );

                if( lValue < 0 )
                {
                    cField[ ulFieldLength++ ] = '-';
                    lValue = -lValue;
                }

                ulFieldLength += prvFormatUnsigned( &cField[ ulFieldLength ], ( uint32_t ) lValue, 10U, 0 );
                break;
            }

            case 'u':
                ulFieldLength = prvFormatUnsigned( cField, va_arg( xArgs, uint32_t ), 10U, 0 );
                break;

            case 'x':
            case 'p':
                ulFieldLength = prvFormatUnsigned( cField, va_arg( xArgs, uint32_t ), 16U, 0 );
                break;

            case 'X':
                ulFieldLength = prvFormatUnsigned( cField, va_arg( xArgs, uint32_t ), 16U, 1 );
                break;

            case '%':
                cField[ ulFieldLength++ ] = '%';
                break;

            default:
                cField[ ulFieldLength++ ] = '?';
                break;
        }

        if( *pcFormat != '\0' )
        {
            pcFormat++;
        }

        if( pcString != NULL )
        {
            while( ( *pcString != '\0' ) && ( ulLength < ( logLINE_MAX - 1U ) ) )
            {
                cLine[ ulLength++ ] = *pcString++;
            }

            continue;
        }

        while( ( ulWidth > ulFieldLength ) && ( ulLength < ( logLINE_MAX - 16U ) ) )
        {
            cLine[ ulLength++ ] = cPad;
            ulWidth--;
        }

        for( uint32_t i = 0; i < ulFieldLength; i++ )
        {
            cLine[ ulLength++ ] = cField[ i ];
        }
    }

    prvRingWrite( cLine, ulLength );
}
/*-----------------------------------------------------------*/

void vM4LogPrintf( const char * pcFormat,
                   ... )
{
    va_list xArgs;

    va_start( xArgs, pcFormat );
    vM4LogVPrintf( pcFormat, xArgs );
    va_end( xArgs );
}
/*-----------------------------------------------------------*/

void vM4LogWrite( const char * pcText,
                  uint32_t ulLength )
{
    prvRingWrite( pcText, ulLength );
}
/*-----------------------------------------------------------*/

void vM4LogPutString( const char * pcString )
{
    uint32_t ulLength = 0;

    while( pcString[ ulLength ] != '\0' )
    {
        ulLength++;
    }

    prvRingWrite( pcString, ulLength );
}
/*-----------------------------------------------------------*/

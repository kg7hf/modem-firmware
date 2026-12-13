/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later AND MIT
 * Portions Copyright (C) 2026 CORTEX_A7_STM32MP157_DK_GCC demo contributors.
 * The local demo MIT notice is retained in third_party/notices/A7-demo-MIT.txt.
 */

/*
 * Polled console on UART4 (DK1/DK2: TX = PG11 AF6, RX = PB2 AF8).
 */

#include <stdarg.h>
#include <stdint.h>

#include "stm32mp1xx.h"
#include "board.h"
#include "console.h"

#define consoleUART             UART4
#define consoleTX_PORT          GPIOG
#define consoleTX_PIN           11UL
#define consoleTX_AF            6UL
#define consoleRX_PORT          GPIOB
#define consoleRX_PIN           2UL
#define consoleRX_AF            8UL

#define consoleGPIO_MODE_AF     2UL
#define consoleUART24SRC_HSI    ( 0x2UL ) /* hsi_ker_ck. */

/* Set by the '-' flag while one conversion is being formatted. */
static int xLeftJustify = 0;

/*-----------------------------------------------------------*/

static void prvSetPinAlternateFunction( GPIO_TypeDef * pxPort,
                                        uint32_t ulPin,
                                        uint32_t ulAF )
{
    uint32_t ulShift2 = ulPin * 2UL;
    uint32_t ulShift4 = ( ulPin % 8UL ) * 4UL;

    pxPort->MODER = ( pxPort->MODER & ~( 3UL << ulShift2 ) ) | ( consoleGPIO_MODE_AF << ulShift2 );
    pxPort->PUPDR &= ~( 3UL << ulShift2 );
    pxPort->OTYPER &= ~( 1UL << ulPin );
    pxPort->AFR[ ulPin / 8UL ] = ( pxPort->AFR[ ulPin / 8UL ] & ~( 0xFUL << ulShift4 ) ) | ( ulAF << ulShift4 );
}
/*-----------------------------------------------------------*/

void vConsoleInit( uint32_t ulBaudRate )
{
    uint32_t ulKernelClock;

    RCC->MP_AHB4ENSETR = RCC_MP_AHB4ENSETR_GPIOGEN | RCC_MP_AHB4ENSETR_GPIOBEN;
    RCC->MP_APB1ENSETR = RCC_MP_APB1ENSETR_UART4EN;
    __DSB();

    RCC->UART24CKSELR = ( RCC->UART24CKSELR & ~RCC_UART24CKSELR_UART24SRC ) | consoleUART24SRC_HSI;
    ulKernelClock = ulBoardHSIFrequency();

    prvSetPinAlternateFunction( consoleTX_PORT, consoleTX_PIN, consoleTX_AF );
    prvSetPinAlternateFunction( consoleRX_PORT, consoleRX_PIN, consoleRX_AF );

    /* The boot ROM may have used UART4 for serial boot: start from a
     * disabled UART. */
    consoleUART->CR1 = 0UL;
    consoleUART->CR2 = 0UL;
    consoleUART->CR3 = 0UL;
    consoleUART->PRESC = 0UL;
    consoleUART->BRR = ( ulKernelClock + ( ulBaudRate / 2UL ) ) / ulBaudRate;
    consoleUART->ICR = 0xFFFFFFFFUL;
    consoleUART->CR1 = USART_CR1_TE | USART_CR1_RE | USART_CR1_UE;
}
/*-----------------------------------------------------------*/

void vConsolePutChar( char cChar )
{
    while( ( consoleUART->ISR & USART_ISR_TXE_TXFNF ) == 0UL )
    {
    }

    consoleUART->TDR = ( uint32_t ) ( uint8_t ) cChar;
}
/*-----------------------------------------------------------*/

int32_t lConsoleGetChar( void )
{
    const uint32_t ulISR = consoleUART->ISR;

    /* An overrun (or a framing or noise error) stops nothing, but clear it
     * so the next character is received. */
    if( ( ulISR & ( USART_ISR_ORE | USART_ISR_FE | USART_ISR_NE | USART_ISR_PE ) ) != 0UL )
    {
        consoleUART->ICR = USART_ICR_ORECF | USART_ICR_FECF | USART_ICR_NECF | USART_ICR_PECF;
    }

    if( ( ulISR & USART_ISR_RXNE_RXFNE ) != 0UL )
    {
        return ( int32_t ) ( consoleUART->RDR & 0xFFUL );
    }

    return -1;
}
/*-----------------------------------------------------------*/

/* Without FreeRTOS (or before an image supplies them): no lock. */
__attribute__( ( weak ) ) uint32_t ulConsoleLockHook( void )
{
    return 0UL;
}

__attribute__( ( weak ) ) void vConsoleUnlockHook( uint32_t ulTaken )
{
    ( void ) ulTaken;
}

uint32_t ulConsoleLock( void )
{
    return ulConsoleLockHook();
}

void vConsoleUnlock( uint32_t ulTaken )
{
    vConsoleUnlockHook( ulTaken );
}
/*-----------------------------------------------------------*/

static void prvPutString( const char * pcString )
{
    while( *pcString != '\0' )
    {
        vConsolePutChar( *pcString );
        pcString++;
    }
}

void vConsolePutString( const char * pcString )
{
    const uint32_t ulTaken = ulConsoleLock();

    prvPutString( pcString );
    vConsoleUnlock( ulTaken );
}
/*-----------------------------------------------------------*/

static void prvPutPadded( const char * pcText,
                          uint32_t ulLength,
                          uint32_t ulWidth,
                          char cPad )
{
    uint32_t ulPadding = ( ulWidth > ulLength ) ? ( ulWidth - ulLength ) : 0UL;

    if( xLeftJustify == 0 )
    {
        while( ulPadding > 0UL )
        {
            vConsolePutChar( cPad );
            ulPadding--;
        }
    }

    while( ulLength > 0UL )
    {
        vConsolePutChar( *pcText );
        pcText++;
        ulLength--;
    }

    while( ulPadding > 0UL )
    {
        vConsolePutChar( ' ' );
        ulPadding--;
    }
}
/*-----------------------------------------------------------*/

static void prvPutNumber( uint32_t ulValue,
                          uint32_t ulBase,
                          int xUpperCase,
                          int xNegative,
                          uint32_t ulWidth,
                          char cPad )
{
    char cBuffer[ 12 ];
    uint32_t ulLength = 0;
    const char * pcDigits = xUpperCase ? "0123456789ABCDEF" : "0123456789abcdef";

    do
    {
        cBuffer[ sizeof( cBuffer ) - 1UL - ulLength ] = pcDigits[ ulValue % ulBase ];
        ulValue /= ulBase;
        ulLength++;
    } while( ulValue != 0UL );

    if( xNegative )
    {
        if( cPad == '0' )
        {
            vConsolePutChar( '-' );

            if( ulWidth > 0UL )
            {
                ulWidth--;
            }
        }
        else
        {
            cBuffer[ sizeof( cBuffer ) - 1UL - ulLength ] = '-';
            ulLength++;
        }
    }

    prvPutPadded( &cBuffer[ sizeof( cBuffer ) - ulLength ], ulLength, ulWidth, cPad );
}
/*-----------------------------------------------------------*/

static void prvVPrintf( const char * pcFormat,
                        va_list xArgs )
{
    while( *pcFormat != '\0' )
    {
        char cPad = ' ';
        uint32_t ulWidth = 0;

        if( *pcFormat != '%' )
        {
            vConsolePutChar( *pcFormat );
            pcFormat++;
            continue;
        }

        pcFormat++;
        xLeftJustify = 0;

        if( *pcFormat == '-' )
        {
            xLeftJustify = 1;
            pcFormat++;
        }

        if( ( *pcFormat == '0' ) && ( xLeftJustify == 0 ) )
        {
            cPad = '0';
            pcFormat++;
        }

        while( ( *pcFormat >= '0' ) && ( *pcFormat <= '9' ) )
        {
            ulWidth = ( ulWidth * 10UL ) + ( uint32_t ) ( *pcFormat - '0' );
            pcFormat++;
        }

        /* long and int are both 32 bits on this target. */
        while( *pcFormat == 'l' )
        {
            pcFormat++;
        }

        switch( *pcFormat )
        {
            case 'c':
               {
                   char cChar = ( char ) va_arg( xArgs, int );
                   prvPutPadded( &cChar, 1UL, ulWidth, ' ' );
               }
               break;

            case 's':
               {
                   const char * pcString = va_arg( xArgs, const char * );
                   uint32_t ulLength = 0;

                   if( pcString == ( const char * ) 0 )
                   {
                       pcString = "(null)";
                   }

                   while( pcString[ ulLength ] != '\0' )
                   {
                       ulLength++;
                   }

                   prvPutPadded( pcString, ulLength, ulWidth, ' ' );
               }
               break;

            case 'd':
            case 'i':
               {
                   int32_t lValue = va_arg( xArgs, int32_t );

                   if( lValue < 0 )
                   {
                       prvPutNumber( 0UL - ( uint32_t ) lValue, 10UL, 0, 1, ulWidth, cPad );
                   }
                   else
                   {
                       prvPutNumber( ( uint32_t ) lValue, 10UL, 0, 0, ulWidth, cPad );
                   }
               }
               break;

            case 'u':
                prvPutNumber( va_arg( xArgs, uint32_t ), 10UL, 0, 0, ulWidth, cPad );
                break;

            case 'x':
                prvPutNumber( va_arg( xArgs, uint32_t ), 16UL, 0, 0, ulWidth, cPad );
                break;

            case 'X':
                prvPutNumber( va_arg( xArgs, uint32_t ), 16UL, 1, 0, ulWidth, cPad );
                break;

            case 'p':
                prvPutString( "0x" );
                prvPutNumber( ( uint32_t ) va_arg( xArgs, void * ), 16UL, 0, 0, 8UL, '0' );
                break;

            case '%':
                vConsolePutChar( '%' );
                break;

            case '\0':
                return;

            default:
                vConsolePutChar( '%' );
                vConsolePutChar( *pcFormat );
                break;
        }

        pcFormat++;
    }
}
/*-----------------------------------------------------------*/

void vConsoleVPrintf( const char * pcFormat,
                      va_list xArgs )
{
    const uint32_t ulTaken = ulConsoleLock();

    prvVPrintf( pcFormat, xArgs );
    vConsoleUnlock( ulTaken );
}

void vConsolePrintf( const char * pcFormat,
                     ... )
{
    va_list xArgs;

    va_start( xArgs, pcFormat );
    vConsoleVPrintf( pcFormat, xArgs );
    va_end( xArgs );
}
/*-----------------------------------------------------------*/

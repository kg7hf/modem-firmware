/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * The radio service's work: binds a radio's USB serial ports (TinyUSB CDC
 * host: CP210x or CDC-ACM) to RadioLink_t under the radio setup in force
 * (radio_select_service.h: the model chosen from modem-terminal, or
 * automatic), drives its control (CI-V or Yaesu CAT), and starts its USB
 * audio.  See radio.h and radio_link.h.  The service task
 * (radio_service.cpp) calls everything here except the RadioLink_t
 * operations it hands out.
 *
 * Rules this file keeps:
 *   - One owner for radio control: the radio service's task.  The radio's
 *     control (radio_civ.h, radio_civ.hpp) runs only there - the start-up
 *     unkey, reconnection and the TX limit here, and the station's scan steps
 *     from the service - and connection changes take xRadioLock.
 *   - Every USB request and CI-V exchange made here is bounded
 *     (usb_request.h, radio-control-full's IcomCiv), so every call returns
 *     to the service,
 *     which stays supervised and keeps the software TX limit.
 *   - Nothing here sleeps to wait: a start-up unkey that fails is retried by
 *     vRadioLinkPoll() once radioUNKEY_RETRY_MS has passed.
 */

#include <stdbool.h>
#include <stdint.h>

#include "FreeRTOS.h"
#include "task.h"
#include "semphr.h"

#include "tusb.h"
#include "radio_host_port.h"
#include "radio.h"
#include "radio_civ.h"
#include "radio_link.h"
#include "radio_select_service.h"
#include "usb_audio_host.h"
#include "usb_request.h"

#define radioCOMMAND_WAIT_MS      3000U       /* an application command waits this long for the radio */

#define radioUNKEY_ATTEMPTS       5U          /* the radio may still be starting */
#define radioUNKEY_RETRY_MS       1000U

#define radioNO_PORT              0xFFU


/* One CDC host port as a RadioLink_t. */
typedef struct
{
    volatile uint8_t ucIndex;   /* TinyUSB CDC index, radioNO_PORT when absent */
    volatile uint8_t ucDaddr;   /* the device it was on */
    volatile bool xOpen;
} UsbSerialLink_t;

static SemaphoreHandle_t xRadioLock;
static UsbSerialLink_t xCivPort = { radioNO_PORT, 0, false };
static UsbSerialLink_t xAuxPort = { radioNO_PORT, 0, false };
static RadioBindPlan_t xConnectedPlan;   /* the bound radio's plan, while xCivPort is bound */

/* Start-up unkey still to confirm: the attempts made so far (0: none
 * pending), and the tick count at which the next one is due. */
static uint32_t ulUnkeyAttempts;
static TickType_t xNextUnkeyTick;

/* The string descriptor is read by the EHCI's DMA: CFG_TUH_MEM_SECTION. */
CFG_TUH_MEM_SECTION static uint16_t usSerialString[ 40 ] CFG_TUH_MEM_ALIGN;

/*-----------------------------------------------------------
 * RadioLink_t over a TinyUSB CDC host port.
 *----------------------------------------------------------*/

static bool prvLinkIsOpen( void * pvLink )
{
    UsbSerialLink_t * pxPort = ( UsbSerialLink_t * ) pvLink;

    return pxPort->xOpen && tuh_cdc_mounted( pxPort->ucIndex );
}

static int32_t prvLinkRead( void * pvLink,
                            uint8_t * pucBuffer,
                            uint32_t ulLength )
{
    UsbSerialLink_t * pxPort = ( UsbSerialLink_t * ) pvLink;

    if( !prvLinkIsOpen( pvLink ) )
    {
        return -1;
    }

    return ( int32_t ) tuh_cdc_read( pxPort->ucIndex, pucBuffer, ulLength );
}

static bool prvLinkWrite( void * pvLink,
                          const uint8_t * pucBuffer,
                          uint32_t ulLength,
                          uint32_t ulTimeoutMs )
{
    UsbSerialLink_t * pxPort = ( UsbSerialLink_t * ) pvLink;
    const TickType_t xStart = xTaskGetTickCount();
    uint32_t ulDone = 0;

    while( ulDone < ulLength )
    {
        if( !prvLinkIsOpen( pvLink ) )
        {
            return false;
        }

        ulDone += tuh_cdc_write( pxPort->ucIndex, &pucBuffer[ ulDone ], ulLength - ulDone );
        ( void ) tuh_cdc_write_flush( pxPort->ucIndex );

        if( ulDone < ulLength )
        {
            if( ( xTaskGetTickCount() - xStart ) >= pdMS_TO_TICKS( ulTimeoutMs ) )
            {
                return false;
            }

            vTaskDelay( 1 );
        }
    }

    return true;
}

static const RadioLink_t xCivLink = { prvLinkIsOpen, prvLinkRead, prvLinkWrite, &xCivPort };
static const RadioLink_t xAuxLink = { prvLinkIsOpen, prvLinkRead, prvLinkWrite, &xAuxPort };

/*-----------------------------------------------------------
 * The one owner of radio control.
 *----------------------------------------------------------*/

static bool prvLock( uint32_t ulWaitMs )
{
    return xSemaphoreTake( xRadioLock, pdMS_TO_TICKS( ulWaitMs ) ) == pdPASS;
}

static void prvUnlock( void )
{
    ( void ) xSemaphoreGive( xRadioLock );
}

/*-----------------------------------------------------------*/

/* The last character of the device's serial string ('A', 'B'), or 0. */
static char prvSerialSuffix( uint8_t ucDaddr )
{
    uint32_t ulChars;
    uint16_t usLast;
    uintptr_t xToken;

    usSerialString[ 0 ] = 0;
    xToken = xUsbRequestBegin();

    if( !xUsbRequestWait( tuh_descriptor_get_serial_string( ucDaddr, 0x0409, usSerialString, sizeof( usSerialString ),
                                                            vUsbRequestComplete, xToken ),
                          xToken, usbreqTIMEOUT_MS, NULL ) )
    {
        return 0;
    }

    /* String descriptor: bLength, bDescriptorType, then UTF-16LE. */
    ulChars = ( ( usSerialString[ 0 ] & 0xFFU ) - 2U ) / 2U;

    if( ( ulChars == 0U ) || ( ulChars >= ( sizeof( usSerialString ) / 2U ) ) )
    {
        return 0;
    }

    usLast = usSerialString[ ulChars ];
    return ( usLast < 0x80U ) ? ( char ) usLast : 0;
}

/* The plan's baud, 8 data bits, no parity, its stop bits; DTR and RTS
 * deasserted (on an IC-9100 or a Digirig either can key the transmitter);
 * every request bounded. */
static bool prvConfigurePort( uint8_t ucIndex,
                              uint32_t ulBaud,
                              uint8_t ucStopBits )
{
    uintptr_t xToken = xUsbRequestBegin();

    if( !xUsbRequestWait( tuh_cdc_set_control_line_state( ucIndex, 0, vUsbRequestComplete, xToken ),
                          xToken, usbreqTIMEOUT_MS, NULL ) )
    {
        return false;
    }

    /* Baud rate and format together.  A CDC-ACM port takes them in one
     * SET_LINE_CODING, which TinyUSB refuses to send with the 0 data bits a
     * port has before its first line coding; a CP210x gets two requests. */
    {
        const cdc_line_coding_t xCoding =
        {
            .bit_rate  = ulBaud,
            .stop_bits = ( ucStopBits == 2U ) ? CDC_LINE_CODING_STOP_BITS_2 : CDC_LINE_CODING_STOP_BITS_1,
            .parity    = CDC_LINE_CODING_PARITY_NONE,
            .data_bits = 8
        };

        xToken = xUsbRequestBegin();

        if( !xUsbRequestWait( tuh_cdc_set_line_coding( ucIndex, &xCoding, vUsbRequestComplete, xToken ),
                              xToken, usbreqTIMEOUT_MS, NULL ) )
        {
            return false;
        }
    }

    ( void ) tuh_cdc_read_clear( ucIndex );
    return true;
}
/*-----------------------------------------------------------*/

/* One start-up unkey attempt; under xRadioLock.  Until one succeeds the
 * radio's state stays unconfirmed, so the CI-V driver refuses TX.  A failed
 * attempt is retried by vRadioLinkPoll(), up to radioUNKEY_ATTEMPTS. */
static void prvUnkeyAttempt( void )
{
    const RadioStatus_t xStatus = xRadioCivForceUnkey();

    ulUnkeyAttempts++;

    if( xStatus == eRadioOK )
    {
        uint32_t ulHertz = 0;

        ulUnkeyAttempts = 0;
        ( void ) xRadioCivReadFrequency( &ulHertz );
        vRadioHostLog( "radio: %s (%s) unkeyed, RX confirmed, %u Hz\r\n", xConnectedPlan.pcName,
                       ( xConnectedPlan.eProtocol == eRadioProtocolYaesuCat ) ? "Yaesu CAT" : "Icom CI-V", ( unsigned ) ulHertz );
    }
    else if( prvLinkIsOpen( &xCivPort ) && ( ulUnkeyAttempts < radioUNKEY_ATTEMPTS ) )
    {
        vRadioHostLog( "radio: start-up unkey attempt %u: %s\r\n", ( unsigned ) ulUnkeyAttempts, pcRadioStatusText( xStatus ) );
        xNextUnkeyTick = xTaskGetTickCount() + pdMS_TO_TICKS( radioUNKEY_RETRY_MS );
    }
    else
    {
        ulUnkeyAttempts = 0;
        vRadioHostLog( "radio: RX NOT CONFIRMED at connection (%s): TX refused; check the radio\r\n",
                       pcRadioStatusText( xStatus ) );
    }
}

/* Under xRadioLock: the CI-V port is configured; start the start-up unkey. */
static void prvCivConnected( void )
{
    ulUnkeyAttempts = 0;
    prvUnkeyAttempt();
}

static void prvSerialUnmounted( uint8_t ucIndex )
{
    if( xCivPort.ucIndex == ucIndex )
    {
        ( void ) prvLock( portMAX_DELAY );   /* let a running command finish (its exchanges are bounded) */
        xCivPort.xOpen = false;
        xCivPort.ucIndex = radioNO_PORT;
        ulUnkeyAttempts = 0;   /* the next connection starts its own */
        vRadioCivLinkLost();
        prvUnlock();
        vRadioSelectWaiting( "the radio's control port was removed" );
        vRadioHostLog( "radio: control port removed; radio state unknown until it returns\r\n" );
    }
    else if( xAuxPort.ucIndex == ucIndex )
    {
        xAuxPort.xOpen = false;
        xAuxPort.ucIndex = radioNO_PORT;
        vRadioHostLog( "radio: port B removed\r\n" );
    }
}

static void prvSerialMounted( uint8_t ucIndex )
{
    tuh_itf_info_t xInfo;
    uint16_t usVID = 0;
    uint16_t usPID = 0;
    char cSuffix;
    UsbSerialLink_t * pxPort;
    RadioBindPlan_t xPlan;
    const RadioBindPlan_t * const pxProfile = &xPlan;

    if( !tuh_cdc_itf_get_info( ucIndex, &xInfo ) )
    {
        return;
    }

    ( void ) tuh_vid_pid_get( xInfo.daddr, &usVID, &usPID );

    /* Nothing is bound before the control role has handed over the radio
     * setup: an FT-817's interface would otherwise be taken for an
     * IC-9100.  The first setup rebinds every port already mounted. */
    if( !xRadioSelectReady() )
    {
        vRadioHostLog( "radio: serial port %u (%04x:%04x) waits for the radio setup\r\n", ( unsigned ) ucIndex,
                       ( unsigned ) usVID, ( unsigned ) usPID );
        return;
    }

    if( !xRadioSelectPlan( usVID, usPID, &xPlan ) )
    {
        vRadioHostLog( "radio: serial port %u (%04x:%04x) is not a radio the setup accepts\r\n", ( unsigned ) ucIndex,
                       ( unsigned ) usVID, ( unsigned ) usPID );

        if( xCivPort.ucIndex == radioNO_PORT )
        {
            vRadioSelectWaiting( "no serial device the radio setup accepts is attached" );
        }

        return;
    }

    if( pxProfile->xPairedPorts )
    {
        cSuffix = prvSerialSuffix( xInfo.daddr );
        pxPort = ( cSuffix == 'A' ) ? &xCivPort : ( cSuffix == 'B' ) ? &xAuxPort : NULL;
    }
    else
    {
        cSuffix = 'A';
        pxPort = &xCivPort;   /* the first port is control; any later one is refused below */
    }

    if( pxPort == NULL )
    {
        vRadioHostLog( "radio: %s serial port %u has no A/B role; not used\r\n", pxProfile->pcName, ( unsigned ) ucIndex );
        return;
    }

    /* The role is still held: by this same index re-mounted (its unmount was
     * lost), or by a port that is gone.  Release it first. */
    if( ( pxPort->ucIndex != radioNO_PORT ) &&
        ( ( pxPort->ucIndex == ucIndex ) || !tuh_cdc_mounted( pxPort->ucIndex ) ) )
    {
        prvSerialUnmounted( pxPort->ucIndex );
    }

    if( pxPort->ucIndex != radioNO_PORT )
    {
        vRadioHostLog( "radio: %s serial port %u: role %c already taken by port %u; not used\r\n", pxProfile->pcName,
                       ( unsigned ) ucIndex, cSuffix, ( unsigned ) pxPort->ucIndex );
        return;
    }

    if( pxPort == &xCivPort )
    {
        ( void ) prvLock( portMAX_DELAY );

        /* A fresh driver for this connection, for the plan's model, bound
         * before the port opens.  It knows nothing of the radio until the
         * start-up force-unkey below. */
        if( !xRadioCivBind( &xCivLink, &xPlan ) )
        {
            prvUnlock();
            vRadioSelectRefused( xPlan.usModel, usVID, usPID, "the radio driver refused the setup" );
            vRadioHostLog( "radio: %s driver refused the setup; port not used\r\n", xPlan.pcName );
            return;
        }

        xConnectedPlan = xPlan;
    }

    pxPort->ucIndex = ucIndex;
    pxPort->ucDaddr = xInfo.daddr;

    if( !prvConfigurePort( ucIndex, xPlan.ulBaud, xPlan.ucStopBits ) )
    {
        vRadioHostLog( "radio: port %c (serial %u) configuration failed; port not used, TX refused\r\n", cSuffix,
                       ( unsigned ) ucIndex );

        if( pxPort == &xCivPort )
        {
            vRadioSelectRefused( xPlan.usModel, usVID, usPID, "the control port's configuration failed" );
        }
    }
    else
    {
        pxPort->xOpen = true;
        vRadioHostLog( "radio: %s port %c on serial %u, %u 8N%u, DTR/RTS off\r\n", xPlan.pcName, cSuffix, ( unsigned ) ucIndex,
                       ( unsigned ) xPlan.ulBaud, ( unsigned ) xPlan.ucStopBits );

        if( pxPort == &xCivPort )
        {
            vRadioSelectBound( &xPlan, usVID, usPID, ucIndex );
            prvCivConnected();
        }
    }

    if( pxPort == &xCivPort )
    {
        prvUnlock();
    }
}
/*-----------------------------------------------------------*/

/* A new radio setup: end the old binding (the station applies one only
 * with receive, scan and transmission stopped, so the radio is receiving;
 * the force-unkey is the checked end all the same), release both ports and
 * bind every mounted serial port again under the new setup. */
static void prvRebind( void )
{
    if( xCivPort.ucIndex != radioNO_PORT )
    {
        if( prvLock( radioCOMMAND_WAIT_MS ) )
        {
            const RadioStatus_t xStatus = xRadioCivForceUnkey();

            prvUnlock();
            vRadioHostLog( "radio: radio setup changed: unkey %s, rebinding\r\n", pcRadioStatusText( xStatus ) );
        }

        prvSerialUnmounted( xCivPort.ucIndex );
    }
    else
    {
        vRadioHostLog( "radio: radio setup in force; binding the attached serial ports\r\n" );
    }

    if( xAuxPort.ucIndex != radioNO_PORT )
    {
        prvSerialUnmounted( xAuxPort.ucIndex );
    }

    vRadioSelectWaiting( "no serial device the radio setup accepts is attached" );

    for( uint8_t ucIndex = 0; ucIndex < CFG_TUH_CDC; ucIndex++ )
    {
        if( tuh_cdc_mounted( ucIndex ) )
        {
            prvSerialMounted( ucIndex );
        }
    }
}
/*-----------------------------------------------------------*/

/* After a lost event: make the ports and the audio match TinyUSB's devices. */
void vRadioLinkReconcile( void )
{
    UsbSerialLink_t * const pxPorts[] = { &xCivPort, &xAuxPort };
    tuh_itf_info_t xInfo;

    vRadioHostLog( "radio: connection event lost; reconciling with the USB devices\r\n" );

    for( uint32_t i = 0; i < ( sizeof( pxPorts ) / sizeof( pxPorts[ 0 ] ) ); i++ )
    {
        const uint8_t ucIndex = pxPorts[ i ]->ucIndex;

        if( ( ucIndex != radioNO_PORT ) &&
            ( !tuh_cdc_mounted( ucIndex ) || !tuh_cdc_itf_get_info( ucIndex, &xInfo ) || ( xInfo.daddr != pxPorts[ i ]->ucDaddr ) ) )
        {
            prvSerialUnmounted( ucIndex );   /* gone, or now another device */
        }
    }

    for( uint8_t ucIndex = 0; ucIndex < CFG_TUH_CDC; ucIndex++ )
    {
        if( tuh_cdc_mounted( ucIndex ) && ( ucIndex != xCivPort.ucIndex ) && ( ucIndex != xAuxPort.ucIndex ) )
        {
            prvSerialMounted( ucIndex );
        }
    }

    {
        const uint8_t ucAudio = ucUsbAudioDevice();
        const RadioAudio_t xAudio = xUsbAudioGetRadioAudio();

        if( ( ucAudio != 0U ) && !xAudio.pxOps->pxIsRunning( xAudio.pvAudio ) )
        {
            ( void ) xUsbAudioStart( ucAudio );
        }
    }
}

/*-----------------------------------------------------------
 * The service's entry points (radio_link.h).
 *----------------------------------------------------------*/

void vRadioLinkInit( void )
{
    vUsbRequestInit();
    xRadioLock = xSemaphoreCreateMutex();
    configASSERT( xRadioLock != NULL );
}

void vRadioLinkSerialMounted( uint8_t ucIndex )
{
    prvSerialMounted( ucIndex );
}

void vRadioLinkSerialUnmounted( uint8_t ucIndex )
{
    prvSerialUnmounted( ucIndex );
}

void vRadioLinkAudioMounted( uint8_t ucDaddr )
{
    ( void ) xUsbAudioStart( ucDaddr );
}

void vRadioLinkAudioUnmounted( void )
{
    vRadioHostLog( "radio: USB audio removed\r\n" );
}

void vRadioLinkPoll( void )
{
    /* A radio setup handed over since the last poll. */
    if( xRadioSelectTakeChange() )
    {
        prvRebind();
    }

    /* The next start-up unkey attempt, once it is due. */
    if( ( ulUnkeyAttempts != 0U ) && ( ( int32_t ) ( xTaskGetTickCount() - xNextUnkeyTick ) >= 0 ) &&
        prvLock( radioCOMMAND_WAIT_MS ) )
    {
        if( ulUnkeyAttempts != 0U )
        {
            prvUnkeyAttempt();
        }

        prvUnlock();
    }

    /* Software TX limit. */
    if( xRadioCivTransmitExpired() && prvLock( radioCOMMAND_WAIT_MS ) )
    {
        const RadioStatus_t xStatus = xRadioCivEndExpiredTransmission();

        prvUnlock();
        vRadioHostLog( "radio: TX limit reached, unkey: %s\r\n", pcRadioStatusText( xStatus ) );
    }
}
/*-----------------------------------------------------------*/

const RadioLink_t * pxRadioGetAuxLink( void )
{
    return &xAuxLink;
}

RadioAudio_t xRadioGetAudio( void )
{
    return xUsbAudioGetRadioAudio();   /* the AUX codec path will be selectable here */
}

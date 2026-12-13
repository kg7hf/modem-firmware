/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * USB Audio Class 1 and 2 host (full speed): class driver, stream start/stop
 * and the sample rings behind RadioAudio_t.  See usb_audio_host.h.
 *
 * The version comes from the interfaces' bInterfaceProtocol (0x20 = UAC2).
 *
 * UAC1 descriptors used (USB Audio 1.0, 4.5):
 *   AS interface      9 bytes, class 1 subclass 2, one per alternate setting
 *   AS general        CS_INTERFACE subtype 1: wFormatTag at [5..6] (1 = PCM)
 *   Format type I     CS_INTERFACE subtype 2: [4] channels, [5] subframe
 *                     bytes, [6] bits, [7] rate count (0 = range), 3-byte
 *                     rates from [8]
 *   Endpoint          9 bytes, isochronous
 *   AS endpoint       CS_ENDPOINT subtype 1: [3] bit 0 = sampling-rate control
 *   Rate              SET_CUR to the endpoint, 3 bytes
 *
 * UAC2 descriptors used (USB Audio 2.0, 4.7 and 4.9):
 *   Clock source      AC CS_INTERFACE subtype 0x0A: [3] clock ID,
 *                     [5] bits 0-1 frequency control (3 = programmable)
 *   AS general        CS_INTERFACE subtype 1: [6..9] bmFormats (bit 0 PCM),
 *                     [10] channels
 *   Format type I     CS_INTERFACE subtype 2: [4] subslot bytes, [5] bits
 *                     (no rates: the clock has them)
 *   Endpoint          7 bytes, isochronous
 *   Rate              SET CUR (if programmable), then GET CUR, of the clock's
 *                     sampling-frequency control, 4 bytes: must read 48000
 */

#include <stdbool.h>
#include <stdint.h>

#include "FreeRTOS.h"
#include "task.h"

#include "tusb.h"
#include "host/usbh_pvt.h"
#include "ehci_iso.h"
#include "radio_host_port.h"
#include "usb_audio_host.h"
#include "usb_request.h"

/* Ring data before its index, between the EHCI interrupt and a task (a DMB
 * on Arm; no chip header needed). */
#define uacMEMORY_BARRIER()    __atomic_thread_fence( __ATOMIC_SEQ_CST )

#define uacSUBCLASS_CONTROL        1U
#define uacSUBCLASS_STREAMING      2U
#define uacAS_GENERAL              1U
#define uacFORMAT_TYPE             2U
#define uacFORMAT_TYPE_I           1U
#define uacFORMAT_PCM              1U
#define uacSET_CUR                 0x01U
#define uacGET_CUR                 0x81U
#define uacSAMPLING_FREQ_CONTROL   0x01U
#define uacGET_MIN                 0x82U
#define uacGET_MAX                 0x83U
#define uacINPUT_TERMINAL          0x02U      /* UAC1 audio control descriptor subtypes */
#define uacFEATURE_UNIT            0x06U
#define uacMUTE_CONTROL            0x01U      /* feature unit control selectors */
#define uacVOLUME_CONTROL          0x02U
#define uacMAX_UNITS               4U
#define uac2PROTOCOL               0x20U      /* bInterfaceProtocol IP_VERSION_02_00 */
#define uac2CLOCK_SOURCE           0x0AU
#define uac2CUR                    0x01U
#define uac2CLOCK_PROGRAMMABLE     0x03U

/* Ring sizes, powers of two.  Receive holds 341 ms at 48 kHz: the radio
 * service drains it every 5 ms, but a scan step's CI-V exchanges (split,
 * tuner, frequency and mode, each read back) keep that task busy for about
 * 180 ms, and an 85 ms ring lost about 95 ms of audio at every step.
 * Transmit holds 85 ms, refilled every 2 ms while transmitting. */
#define uacRX_RING_SAMPLES         16384U
#define uacTX_RING_SAMPLES         4096U

typedef struct
{
    bool xValid;
    bool xRateControl;
    bool xOnly48k;             /* UAC1: the format lists 48 kHz as its only rate */
    bool xAdaptive;            /* adaptive sync: the device follows the rate the host sends */
    uint8_t ucInterface;
    uint8_t ucAlternate;
    uint8_t ucEndpoint;
    uint8_t ucChannels;
    uint16_t usMaxPacket;
} UacSetting_t;

typedef struct
{
    volatile uint32_t ulHead;
    volatile uint32_t ulTail;
    /* Samples were dropped (the ring was full) before the sample at
     * ulHoleAt.  Set by the interrupt, cleared by the reader once it
     * reaches that sample (prvReceiveHole). */
    volatile uint32_t ulHoleAt;
    volatile bool xHole;
    int16_t sData[ uacRX_RING_SAMPLES ];
} ReceiveRing_t;

typedef struct
{
    volatile uint32_t ulHead;
    volatile uint32_t ulTail;
    int16_t sData[ uacTX_RING_SAMPLES ];
} TransmitRing_t;

/* A UAC1 feature unit (its controls for the master channel and channel 1),
 * and the input terminals, so the log can say which path each unit is on. */
typedef struct
{
    uint8_t ucId;
    uint8_t ucSource;
    uint8_t ucMaster;   /* bmaControls(0), first byte: bit 0 mute, bit 1 volume */
    uint8_t ucChannel1; /* bmaControls(1), first byte */
} UacFeatureUnit_t;

typedef struct
{
    uint8_t ucId;
    uint16_t usType;    /* 0x0101 USB streaming, 0x0201 microphone, ... */
} UacTerminal_t;

typedef struct
{
    uint8_t ucDaddr;           /* 0 when no device */
    uint8_t ucFirstInterface;  /* the audio control interface */
    uint8_t ucLastInterface;
    bool xUac2;
    bool xClockFound;          /* UAC2 */
    bool xClockProgrammable;   /* UAC2 */
    uint8_t ucClockId;         /* UAC2 */
    UacSetting_t xReceive;     /* IN endpoint: radio to us */
    UacSetting_t xTransmit;    /* OUT endpoint: us to radio */
    UacFeatureUnit_t xUnits[ uacMAX_UNITS ];   /* UAC1 */
    uint8_t ucUnitCount;
    UacTerminal_t xTerminals[ uacMAX_UNITS ];  /* UAC1 input terminals */
    uint8_t ucTerminalCount;
    /* Bumped by every connection and removal (USB host task).  A start in
     * the radio task that finds it changed belongs to a retired connection:
     * its result is discarded.  Written with xRunning, the stream handles
     * and ucDaddr inside one critical section. */
    volatile uint32_t ulGeneration;
    volatile bool xRunning;
    int lReceiveStream;
    int lTransmitStream;
    uint32_t ulTransmitPhase;  /* sample-rate accumulator, per 1 ms frame */
    volatile uint32_t ulReceiveOverruns;
    volatile uint32_t ulTransmitUnderruns;
} UacDevice_t;

static UacDevice_t xUac = { .lReceiveStream = -1, .lTransmitStream = -1 };
/* 32 KB: its own section, so each board's linker script puts it where there
 * is room (the DK1: SRAM1 with the rest of .bss; the RT1170: its large
 * buffers, as the M4's TCM is full).  Possibly not zeroed: xUsbAudioStart()
 * resets it before a stream runs. */
__attribute__( ( section( ".bss.uac_rx_ring" ) ) ) static ReceiveRing_t xReceiveRing;
static TransmitRing_t xTransmitRing;
static UsbAudioNotify_t pxNotify;

/* Sampling-rate request data, read by the EHCI's DMA. */
CFG_TUH_MEM_SECTION static uint8_t ucRateData[ 4 ] CFG_TUH_MEM_ALIGN;

/*-----------------------------------------------------------
 * Descriptor parsing (in open(): the descriptors are only valid there).
 *----------------------------------------------------------*/

static bool prvOffers48k( const uint8_t * pucFormat )
{
    const uint8_t ucCount = pucFormat[ 7 ];

    if( ucCount == 0U )
    {
        const uint32_t ulLow = pucFormat[ 8 ] | ( pucFormat[ 9 ] << 8 ) | ( ( uint32_t ) pucFormat[ 10 ] << 16 );
        const uint32_t ulHigh = pucFormat[ 11 ] | ( pucFormat[ 12 ] << 8 ) | ( ( uint32_t ) pucFormat[ 13 ] << 16 );

        return ( pucFormat[ 0 ] >= 14U ) && ( ulLow <= usbaudioSAMPLE_RATE ) && ( usbaudioSAMPLE_RATE <= ulHigh );
    }

    for( uint32_t i = 0; ( i < ucCount ) && ( ( 8U + ( 3U * i ) + 2U ) < pucFormat[ 0 ] ); i++ )
    {
        const uint8_t * pucRate = &pucFormat[ 8U + ( 3U * i ) ];

        if( ( pucRate[ 0 ] | ( pucRate[ 1 ] << 8 ) | ( ( uint32_t ) pucRate[ 2 ] << 16 ) ) == usbaudioSAMPLE_RATE )
        {
            return true;
        }
    }

    return false;
}

/* UAC1: 48 kHz is the format's one discrete rate, so a device without a
 * sampling-rate control can only be running at it. */
static bool prvOnly48k( const uint8_t * pucFormat )
{
    return ( pucFormat[ 7 ] == 1U ) && ( pucFormat[ 0 ] >= 11U ) &&
           ( ( pucFormat[ 8 ] | ( pucFormat[ 9 ] << 8 ) | ( ( uint32_t ) pucFormat[ 10 ] << 16 ) ) == usbaudioSAMPLE_RATE );
}

static uint16_t prvOpen( uint8_t ucRhport,
                         uint8_t ucDaddr,
                         const tusb_desc_interface_t * pxInterface,
                         uint16_t usMaxLength )
{
    const uint8_t * p = ( const uint8_t * ) pxInterface;
    const uint8_t * const pEnd = p + usMaxLength;
    uint8_t ucInterface = 0;
    uint8_t ucAlternate = 0;
    bool xStreaming = false;
    bool xPcm = false;
    bool xFormatOk = false;
    bool xOnly48k = false;
    uint8_t ucChannels = 0;
    UacSetting_t * pxLast = NULL;

    ( void ) ucRhport;

    if( ( pxInterface->bInterfaceClass != TUSB_CLASS_AUDIO ) ||
        ( pxInterface->bInterfaceSubClass != uacSUBCLASS_CONTROL ) ||
        ( xUac.ucDaddr != 0U ) )
    {
        return 0;
    }

    xUac.ucFirstInterface = pxInterface->bInterfaceNumber;
    xUac.ucLastInterface = pxInterface->bInterfaceNumber;
    xUac.xUac2 = ( pxInterface->bInterfaceProtocol == uac2PROTOCOL );
    xUac.xClockFound = false;
    xUac.xClockProgrammable = false;
    xUac.xReceive.xValid = false;
    xUac.xTransmit.xValid = false;
    xUac.ucUnitCount = 0;
    xUac.ucTerminalCount = 0;
    p = tu_desc_next( p );

    while( ( p < pEnd ) && ( tu_desc_len( p ) != 0U ) )
    {
        const uint8_t ucType = tu_desc_type( p );

        if( !xStreaming && xUac.xUac2 && ( ucType == TUSB_DESC_CS_INTERFACE ) && ( p[ 0 ] >= 8U ) &&
            ( p[ 2 ] == uac2CLOCK_SOURCE ) && !xUac.xClockFound )
        {
            /* UAC2 audio control: the (first) clock source sets the rate. */
            xUac.xClockFound = true;
            xUac.ucClockId = p[ 3 ];
            xUac.xClockProgrammable = ( ( p[ 5 ] & 0x03U ) == uac2CLOCK_PROGRAMMABLE );
        }
        else if( !xStreaming && !xUac.xUac2 && ( ucType == TUSB_DESC_CS_INTERFACE ) && ( p[ 2 ] == uacFEATURE_UNIT ) &&
                 ( p[ 0 ] >= 7U ) && ( p[ 5 ] >= 1U ) && ( xUac.ucUnitCount < uacMAX_UNITS ) )
        {
            /* bUnitID, bSourceID, bControlSize, bmaControls(0..n), iFeature. */
            UacFeatureUnit_t * const pxUnit = &xUac.xUnits[ xUac.ucUnitCount++ ];

            pxUnit->ucId = p[ 3 ];
            pxUnit->ucSource = p[ 4 ];
            pxUnit->ucMaster = p[ 6 ];
            pxUnit->ucChannel1 = ( p[ 0 ] >= ( uint8_t ) ( 7U + p[ 5 ] ) ) ? p[ 6 + p[ 5 ] ] : 0U;
        }
        else if( !xStreaming && !xUac.xUac2 && ( ucType == TUSB_DESC_CS_INTERFACE ) && ( p[ 2 ] == uacINPUT_TERMINAL ) &&
                 ( p[ 0 ] >= 6U ) && ( xUac.ucTerminalCount < uacMAX_UNITS ) )
        {
            UacTerminal_t * const pxTerminal = &xUac.xTerminals[ xUac.ucTerminalCount++ ];

            pxTerminal->ucId = p[ 3 ];
            pxTerminal->usType = ( uint16_t ) ( p[ 4 ] | ( p[ 5 ] << 8 ) );
        }
        else if( ucType == TUSB_DESC_INTERFACE )
        {
            const tusb_desc_interface_t * pxItf = ( const tusb_desc_interface_t * ) p;

            if( ( pxItf->bInterfaceClass != TUSB_CLASS_AUDIO ) || ( pxItf->bInterfaceSubClass != uacSUBCLASS_STREAMING ) )
            {
                break;   /* the end of this audio function */
            }

            xStreaming = true;
            ucInterface = pxItf->bInterfaceNumber;
            ucAlternate = pxItf->bAlternateSetting;
            xPcm = false;
            xFormatOk = false;
            xOnly48k = false;
            pxLast = NULL;
            xUac.ucLastInterface = tu_max8( xUac.ucLastInterface, ucInterface );
        }
        else if( xStreaming && ( ucType == TUSB_DESC_CS_INTERFACE ) && !xUac.xUac2 && ( p[ 0 ] >= 7U ) )
        {
            if( p[ 2 ] == uacAS_GENERAL )
            {
                xPcm = ( ( p[ 5 ] | ( p[ 6 ] << 8 ) ) == uacFORMAT_PCM );
            }
            else if( ( p[ 2 ] == uacFORMAT_TYPE ) && ( p[ 0 ] >= 8U ) && ( p[ 3 ] == uacFORMAT_TYPE_I ) )
            {
                ucChannels = p[ 4 ];
                xFormatOk = ( p[ 5 ] == 2U ) && ( p[ 6 ] == 16U ) && ( ucChannels >= 1U ) && ( ucChannels <= 2U ) &&
                            prvOffers48k( p );
                xOnly48k = prvOnly48k( p );
            }
        }
        else if( xStreaming && ( ucType == TUSB_DESC_CS_INTERFACE ) && xUac.xUac2 && ( p[ 0 ] >= 6U ) )
        {
            if( ( p[ 2 ] == uacAS_GENERAL ) && ( p[ 0 ] >= 16U ) )
            {
                xPcm = ( ( p[ 6 ] & 0x01U ) != 0U ) && ( p[ 5 ] == uacFORMAT_TYPE_I );   /* bmFormats PCM, type I */
                ucChannels = p[ 10 ];
            }
            else if( ( p[ 2 ] == uacFORMAT_TYPE ) && ( p[ 3 ] == uacFORMAT_TYPE_I ) )
            {
                /* The rate is the clock's: checked when the stream starts. */
                xFormatOk = ( p[ 4 ] == 2U ) && ( p[ 5 ] == 16U ) && ( ucChannels >= 1U ) && ( ucChannels <= 2U ) &&
                            xUac.xClockFound;
            }
        }
        else if( xStreaming && ( ucType == TUSB_DESC_ENDPOINT ) )
        {
            const tusb_desc_endpoint_t * pxEp = ( const tusb_desc_endpoint_t * ) p;
            const uint16_t usMaxPacket = tu_edpt_packet_size( pxEp );
            const bool xIn = ( tu_edpt_dir( pxEp->bEndpointAddress ) == TUSB_DIR_IN );
            UacSetting_t * pxSetting = xIn ? &xUac.xReceive : &xUac.xTransmit;

            pxLast = NULL;

            if( xPcm && xFormatOk && ( pxEp->bmAttributes.xfer == TUSB_XFER_ISOCHRONOUS ) &&
                ( usMaxPacket <= EHCI_ISO_PACKET_MAX ) &&
                ( usMaxPacket >= ( ( usbaudioSAMPLE_RATE / 1000U ) * 2U * ucChannels ) ) &&
                ( !pxSetting->xValid || ( ucChannels > pxSetting->ucChannels ) ) )
            {
                pxSetting->xValid = true;
                pxSetting->xRateControl = false;
                pxSetting->xOnly48k = xOnly48k;
                pxSetting->xAdaptive = ( pxEp->bmAttributes.sync == 2U );
                pxSetting->ucInterface = ucInterface;
                pxSetting->ucAlternate = ucAlternate;
                pxSetting->ucEndpoint = pxEp->bEndpointAddress;
                pxSetting->ucChannels = ucChannels;
                pxSetting->usMaxPacket = usMaxPacket;
                pxLast = pxSetting;
            }
        }
        else if( ( ucType == TUSB_DESC_CS_ENDPOINT ) && ( pxLast != NULL ) && !xUac.xUac2 && ( p[ 0 ] >= 4U ) )
        {
            pxLast->xRateControl = ( ( p[ 3 ] & uacSAMPLING_FREQ_CONTROL ) != 0U );
        }

        p = tu_desc_next( p );
    }

    if( !xUac.xReceive.xValid && !xUac.xTransmit.xValid )
    {
        return 0;
    }

    taskENTER_CRITICAL();
    xUac.ucDaddr = ucDaddr;
    xUac.ulGeneration++;   /* a new connection */
    taskEXIT_CRITICAL();
    TU_LOG_USBH( "UAC%u clock %u%s\r\n", xUac.xUac2 ? 2U : 1U, xUac.ucClockId,
                 xUac.xClockProgrammable ? " (programmable)" : "" );
    TU_LOG_USBH( "UAC: receive %s itf %u alt %u ep %02X %uch %ub; transmit %s itf %u alt %u ep %02X %uch %ub\r\n",
                 xUac.xReceive.xValid ? "yes" : "no", xUac.xReceive.ucInterface, xUac.xReceive.ucAlternate,
                 xUac.xReceive.ucEndpoint, xUac.xReceive.ucChannels, xUac.xReceive.usMaxPacket,
                 xUac.xTransmit.xValid ? "yes" : "no", xUac.xTransmit.ucInterface, xUac.xTransmit.ucAlternate,
                 xUac.xTransmit.ucEndpoint, xUac.xTransmit.ucChannels, xUac.xTransmit.usMaxPacket );
    return ( uint16_t ) ( p - ( const uint8_t * ) pxInterface );
}

static bool prvSetConfig( uint8_t ucDaddr,
                          uint8_t ucInterface )
{
    ( void ) ucInterface;

    if( pxNotify != NULL )
    {
        pxNotify( ucDaddr, true );
    }

    /* Nothing to send now: the owner starts the streams from its own task.
     * Skip our streaming interfaces too. */
    usbh_driver_set_config_complete( ucDaddr, xUac.ucLastInterface );
    return true;
}

static bool prvXferCb( uint8_t ucDaddr,
                       uint8_t ucEp,
                       xfer_result_t xResult,
                       uint32_t ulBytes )
{
    ( void ) ucDaddr;
    ( void ) ucEp;
    ( void ) xResult;
    ( void ) ulBytes;
    return true;   /* no non-isochronous endpoints used */
}

static void prvClose( uint8_t ucDaddr )
{
    if( ( ucDaddr == 0U ) || ( ucDaddr != xUac.ucDaddr ) )
    {
        return;
    }

    /* Retire the connection first: a start running in the radio task now
     * sees the generation change and discards what it opened. */
    taskENTER_CRITICAL();
    xUac.ulGeneration++;
    xUac.xRunning = false;
    xUac.lReceiveStream = -1;
    xUac.lTransmitStream = -1;
    xUac.ucDaddr = 0;
    taskEXIT_CRITICAL();

    ehci_iso_close_device( ucDaddr );

    if( pxNotify != NULL )
    {
        pxNotify( ucDaddr, false );
    }
}

static bool prvInit( void )
{
    return true;
}

static bool prvDeinit( void )
{
    return true;
}

static const usbh_class_driver_t xUacDriver =
{
    .name       = "UAC",
    .init       = prvInit,
    .deinit     = prvDeinit,
    .open       = prvOpen,
    .set_config = prvSetConfig,
    .xfer_cb    = prvXferCb,
    .close      = prvClose,
};

/* TinyUSB: application class drivers. */
usbh_class_driver_t const * usbh_app_driver_get_cb( uint8_t * pucCount )
{
    *pucCount = 1;
    return &xUacDriver;
}

/*-----------------------------------------------------------
 * Streaming, in the EHCI interrupt.
 *----------------------------------------------------------*/

static uint16_t prvReceivePacket( void * pvContext,
                                  uint8_t * pucPacket,
                                  uint16_t usLength )
{
    const uint32_t ulFrameBytes = 2U * xUac.xReceive.ucChannels;
    const uint32_t ulFrames = usLength / ulFrameBytes;
    ReceiveRing_t * pxRing = &xReceiveRing;
    uint32_t ulHead = pxRing->ulHead;

    ( void ) pvContext;

    for( uint32_t i = 0; i < ulFrames; i++ )
    {
        const uint8_t * pucFrame = &pucPacket[ i * ulFrameBytes ];   /* left (or only) channel */

        if( ( ulHead - pxRing->ulTail ) >= uacRX_RING_SAMPLES )
        {
            xUac.ulReceiveOverruns += ulFrames - i;

            /* The hole is before the next sample written.  While the ring
             * stays full every overrun is at this same position; a second
             * hole before the reader reaches the first is not marked. */
            if( !pxRing->xHole )
            {
                pxRing->ulHoleAt = ulHead;
                uacMEMORY_BARRIER();
                pxRing->xHole = true;
            }

            break;
        }

        pxRing->sData[ ulHead & ( uacRX_RING_SAMPLES - 1U ) ] = ( int16_t ) ( pucFrame[ 0 ] | ( pucFrame[ 1 ] << 8 ) );
        ulHead++;
    }

    uacMEMORY_BARRIER();
    pxRing->ulHead = ulHead;
    return 0;
}

static uint16_t prvTransmitPacket( void * pvContext,
                                   uint8_t * pucPacket,
                                   uint16_t usMax )
{
    const uint32_t ulChannels = xUac.xTransmit.ucChannels;
    TransmitRing_t * pxRing = &xTransmitRing;
    uint32_t ulTail = pxRing->ulTail;
    uint32_t ulAvailable = pxRing->ulHead - ulTail;
    uint32_t ulFrames;
    uint32_t ulBytes;

    ( void ) pvContext;

    /* 48 frames per millisecond at 48 kHz; the accumulator also handles a
     * rate that is not a whole number per millisecond. */
    xUac.ulTransmitPhase += usbaudioSAMPLE_RATE;
    ulFrames = xUac.ulTransmitPhase / 1000U;
    xUac.ulTransmitPhase %= 1000U;
    ulBytes = ulFrames * 2U * ulChannels;

    if( ulBytes > usMax )
    {
        ulFrames = usMax / ( 2U * ulChannels );
        ulBytes = ulFrames * 2U * ulChannels;
    }

    if( ( ulAvailable != 0U ) && ( ulAvailable < ulFrames ) )
    {
        xUac.ulTransmitUnderruns++;   /* ran dry mid-transmission */
    }

    for( uint32_t i = 0; i < ulFrames; i++ )
    {
        int16_t sSample = 0;   /* silence when nothing is queued */

        if( ulAvailable != 0U )
        {
            sSample = pxRing->sData[ ulTail & ( uacTX_RING_SAMPLES - 1U ) ];
            ulTail++;
            ulAvailable--;
        }

        for( uint32_t c = 0; c < ulChannels; c++ )
        {
            pucPacket[ ( ( i * ulChannels ) + c ) * 2U ] = ( uint8_t ) sSample;
            pucPacket[ ( ( ( i * ulChannels ) + c ) * 2U ) + 1U ] = ( uint8_t ) ( ( uint16_t ) sSample >> 8 );
        }
    }

    uacMEMORY_BARRIER();
    pxRing->ulTail = ulTail;
    return ( uint16_t ) ulBytes;
}

/*-----------------------------------------------------------
 * Start / stop (task context).
 *----------------------------------------------------------*/

/* One class request on the control pipe, bounded (usb_request.h); the data
 * stage, if any, in ucRateData. */
static bool prvClassRequest( uint8_t ucDaddr,
                             uint8_t ucRecipient,
                             uint8_t ucDirection,
                             uint8_t ucRequest,
                             uint16_t usIndex,
                             uint16_t usLength )
{
    const tusb_control_request_t xRequest =
    {
        .bmRequestType_bit = { .recipient = ucRecipient, .type = TUSB_REQ_TYPE_CLASS, .direction = ucDirection },
        .bRequest          = ucRequest,
        .wValue            = tu_htole16( uacSAMPLING_FREQ_CONTROL << 8 ),
        .wIndex            = tu_htole16( usIndex ),
        .wLength           = tu_htole16( usLength )
    };
    const uintptr_t xToken = xUsbRequestBegin();
    tuh_xfer_t xXfer =
    {
        .daddr       = ucDaddr,
        .ep_addr     = 0,
        .setup       = &xRequest,
        .buffer      = ucRateData,
        .complete_cb = vUsbRequestComplete,
        .user_data   = xToken
    };

    return xUsbRequestWait( tuh_control_xfer( &xXfer ), xToken, usbreqTIMEOUT_MS, NULL );
}

/* One feature unit request (UAC1 5.2.2.4): wValue = control << 8 | channel,
 * wIndex = unit << 8 | the audio control interface; data in ucRateData. */
static bool prvFeatureRequest( uint8_t ucDaddr,
                               uint8_t ucRequest,
                               uint8_t ucControl,
                               uint8_t ucChannel,
                               uint8_t ucUnit,
                               uint16_t usLength )
{
    const tusb_control_request_t xRequest =
    {
        .bmRequestType_bit = { .recipient = TUSB_REQ_RCPT_INTERFACE, .type = TUSB_REQ_TYPE_CLASS,
                               .direction = ( ( ucRequest & 0x80U ) != 0U ) ? TUSB_DIR_IN : TUSB_DIR_OUT },
        .bRequest          = ucRequest,
        .wValue            = tu_htole16( ( uint16_t ) ( ( ucControl << 8 ) | ucChannel ) ),
        .wIndex            = tu_htole16( ( uint16_t ) ( ( ucUnit << 8 ) | xUac.ucFirstInterface ) ),
        .wLength           = tu_htole16( usLength )
    };
    const uintptr_t xToken = xUsbRequestBegin();
    tuh_xfer_t xXfer =
    {
        .daddr       = ucDaddr,
        .ep_addr     = 0,
        .setup       = &xRequest,
        .buffer      = ucRateData,
        .complete_cb = vUsbRequestComplete,
        .user_data   = xToken
    };

    ucRateData[ 0 ] = ucRateData[ 1 ] = 0;
    return xUsbRequestWait( tuh_control_xfer( &xXfer ), xToken, usbreqTIMEOUT_MS, NULL );
}

/* A volume (1/256 dB, signed) as "-12.5"-style tenths of a dB, or "n/a". */
static int32_t prvVolumeTenths( uint8_t ucDaddr,
                                uint8_t ucRequest,
                                uint8_t ucChannel,
                                uint8_t ucUnit,
                                bool * pxOk )
{
    *pxOk = prvFeatureRequest( ucDaddr, ucRequest, uacVOLUME_CONTROL, ucChannel, ucUnit, 2 );
    return ( ( int32_t ) ( int16_t ) ( ucRateData[ 0 ] | ( ucRateData[ 1 ] << 8 ) ) * 10 ) / 256;
}

/* UAC1: each feature unit's mute and volume, as the device powered up with
 * them (the board does not set them; a PC's mixer does). */
static void prvLogFeatureUnits( uint8_t ucDaddr )
{
    for( uint8_t u = 0; u < xUac.ucUnitCount; u++ )
    {
        const UacFeatureUnit_t * const pxUnit = &xUac.xUnits[ u ];
        uint16_t usSourceType = 0;
        /* Each control on the master channel if it is there, else on channel 1. */
        const uint8_t ucMuteChannel = ( ( pxUnit->ucMaster & 0x01U ) != 0U ) ? 0U : 1U;
        const uint8_t ucVolumeChannel = ( ( pxUnit->ucMaster & 0x02U ) != 0U ) ? 0U : 1U;
        const uint8_t ucControls = ( uint8_t ) ( ( ( ucMuteChannel == 0U ) ? pxUnit->ucMaster : pxUnit->ucChannel1 ) & 0x01U ) |
                                   ( uint8_t ) ( ( ( ucVolumeChannel == 0U ) ? pxUnit->ucMaster : pxUnit->ucChannel1 ) & 0x02U );
        const uint8_t ucChannel = ucVolumeChannel;
        bool xMuteOk = false;
        bool xMuted = false;
        bool xCur = false;
        bool xMin = false;
        bool xMax = false;
        int32_t lCur = 0;
        int32_t lMin = 0;
        int32_t lMax = 0;

        for( uint8_t t = 0; t < xUac.ucTerminalCount; t++ )
        {
            if( xUac.xTerminals[ t ].ucId == pxUnit->ucSource )
            {
                usSourceType = xUac.xTerminals[ t ].usType;
            }
        }

        if( ( ucControls & 0x01U ) != 0U )
        {
            xMuteOk = prvFeatureRequest( ucDaddr, uacGET_CUR, uacMUTE_CONTROL, ucMuteChannel, pxUnit->ucId, 1 );
            xMuted = xMuteOk && ( ucRateData[ 0 ] != 0U );
        }

        if( ( ucControls & 0x02U ) != 0U )
        {
            lCur = prvVolumeTenths( ucDaddr, uacGET_CUR, ucChannel, pxUnit->ucId, &xCur );
            lMin = prvVolumeTenths( ucDaddr, uacGET_MIN, ucChannel, pxUnit->ucId, &xMin );
            lMax = prvVolumeTenths( ucDaddr, uacGET_MAX, ucChannel, pxUnit->ucId, &xMax );
        }

        vRadioHostLog( "audio: feature unit %u (from %u, terminal type %04x), channel %u: mute %s, volume %s%d.%u dB (%d.%u to %d.%u)\r\n",
                       ( unsigned ) pxUnit->ucId, ( unsigned ) pxUnit->ucSource, ( unsigned ) usSourceType, ( unsigned ) ucChannel,
                       ( ( ucControls & 0x01U ) == 0U ) ? "none" : ( !xMuteOk ? "?" : ( xMuted ? "ON" : "off" ) ),
                       ( ( ( ucControls & 0x02U ) == 0U ) || !xCur ) ? "n/a " : "",
                       ( int ) ( lCur / 10 ), ( unsigned ) ( ( lCur < 0 ? -lCur : lCur ) % 10 ),
                       ( int ) ( lMin / 10 ), ( unsigned ) ( ( lMin < 0 ? -lMin : lMin ) % 10 ),
                       ( int ) ( lMax / 10 ), ( unsigned ) ( ( lMax < 0 ? -lMax : lMax ) % 10 ) );
        ( void ) xMin;
        ( void ) xMax;
    }
}

static void prvPutRate( void )
{
    ucRateData[ 0 ] = ( uint8_t ) usbaudioSAMPLE_RATE;
    ucRateData[ 1 ] = ( uint8_t ) ( usbaudioSAMPLE_RATE >> 8 );
    ucRateData[ 2 ] = ( uint8_t ) ( usbaudioSAMPLE_RATE >> 16 );
    ucRateData[ 3 ] = ( uint8_t ) ( usbaudioSAMPLE_RATE >> 24 );
}

static uint32_t prvGetRate( uint32_t ulBytes )
{
    return ucRateData[ 0 ] | ( ucRateData[ 1 ] << 8 ) | ( ( uint32_t ) ucRateData[ 2 ] << 16 ) |
           ( ( ulBytes > 3U ) ? ( ( uint32_t ) ucRateData[ 3 ] << 24 ) : 0U );
}

/* UAC1, one endpoint at 48 kHz, after its alternate setting is selected.
 *   - With a sampling-rate control: SET_CUR must be accepted, and a rate the
 *     device reads back (GET_CUR, optional in UAC1) must be 48000.
 *   - Without one: the format must list 48 kHz as its only rate, or the
 *     endpoint must be adaptive (it locks to the 48 samples per millisecond
 *     the host sends; the IC-9100's PCM2901 playback, 32/44.1/48 kHz).
 * Anything else refuses the stream: no resampling here, and a codec at
 * another rate would feed the modem wrongly timed samples. */
static bool prvUac1Rate48k( uint8_t ucDaddr,
                            const UacSetting_t * pxSetting )
{
    if( !pxSetting->xRateControl )
    {
        if( !pxSetting->xOnly48k && pxSetting->xAdaptive )
        {
            vRadioHostLog( "audio: ep %02x is adaptive: it follows the host's %u Hz\r\n", pxSetting->ucEndpoint,
                           ( unsigned ) usbaudioSAMPLE_RATE );
            return true;
        }

        if( !pxSetting->xOnly48k )
        {
            vRadioHostLog( "audio: ep %02x has no rate control and more than one rate: not started\r\n", pxSetting->ucEndpoint );
        }

        return pxSetting->xOnly48k;
    }

    prvPutRate();

    if( !prvClassRequest( ucDaddr, TUSB_REQ_RCPT_ENDPOINT, TUSB_DIR_OUT, uacSET_CUR, pxSetting->ucEndpoint, 3 ) )
    {
        vRadioHostLog( "audio: ep %02x did not accept %u Hz: not started\r\n", pxSetting->ucEndpoint,
                       ( unsigned ) usbaudioSAMPLE_RATE );
        return false;
    }

    ucRateData[ 0 ] = ucRateData[ 1 ] = ucRateData[ 2 ] = ucRateData[ 3 ] = 0;

    if( prvClassRequest( ucDaddr, TUSB_REQ_RCPT_ENDPOINT, TUSB_DIR_IN, uacGET_CUR, pxSetting->ucEndpoint, 3 ) &&
        ( prvGetRate( 3 ) != usbaudioSAMPLE_RATE ) )
    {
        vRadioHostLog( "audio: ep %02x reads back %u Hz, not %u: not started\r\n", pxSetting->ucEndpoint,
                       ( unsigned ) prvGetRate( 3 ), ( unsigned ) usbaudioSAMPLE_RATE );
        return false;
    }

    return true;
}

/* UAC2: the clock at 48 kHz.  A programmable clock is set, and must accept
 * it; either kind is then read back, and anything but 48000 refuses the
 * streams. */
static bool prvUac2Clock48k( uint8_t ucDaddr )
{
    const uint16_t usIndex = ( uint16_t ) ( ( xUac.ucClockId << 8 ) | xUac.ucFirstInterface );

    if( xUac.xClockProgrammable )
    {
        prvPutRate();

        if( !prvClassRequest( ucDaddr, TUSB_REQ_RCPT_INTERFACE, TUSB_DIR_OUT, uac2CUR, usIndex, 4 ) )
        {
            vRadioHostLog( "audio: clock %u did not accept %u Hz: not started\r\n", xUac.ucClockId,
                           ( unsigned ) usbaudioSAMPLE_RATE );
            return false;
        }
    }

    ucRateData[ 0 ] = ucRateData[ 1 ] = ucRateData[ 2 ] = ucRateData[ 3 ] = 0;

    if( !prvClassRequest( ucDaddr, TUSB_REQ_RCPT_INTERFACE, TUSB_DIR_IN, uac2CUR, usIndex, 4 ) )
    {
        vRadioHostLog( "audio: clock %u rate could not be read: not started\r\n", xUac.ucClockId );
        return false;
    }

    if( prvGetRate( 4 ) != usbaudioSAMPLE_RATE )
    {
        vRadioHostLog( "audio: clock %u runs at %u Hz, not %u: not started\r\n", xUac.ucClockId,
                       ( unsigned ) prvGetRate( 4 ), ( unsigned ) usbaudioSAMPLE_RATE );
        return false;
    }

    return true;
}

/* Bounded SET_INTERFACE. */
static bool prvSetAlternate( uint8_t ucDaddr,
                             uint8_t ucInterface,
                             uint8_t ucAlternate )
{
    const uintptr_t xToken = xUsbRequestBegin();

    return xUsbRequestWait( tuh_interface_set( ucDaddr, ucInterface, ucAlternate, vUsbRequestComplete, xToken ),
                            xToken, usbreqTIMEOUT_MS, NULL );
}

static int prvStartDirection( uint8_t ucDaddr,
                              const UacSetting_t * pxSetting,
                              ehci_iso_cb_t pxCallback )
{
    if( !pxSetting->xValid )
    {
        return -1;
    }

    if( !prvSetAlternate( ucDaddr, pxSetting->ucInterface, pxSetting->ucAlternate ) )
    {
        vRadioHostLog( "audio: set interface %u alt %u failed\r\n", pxSetting->ucInterface, pxSetting->ucAlternate );
        return -1;
    }

    if( !xUac.xUac2 && !prvUac1Rate48k( ucDaddr, pxSetting ) )
    {
        ( void ) prvSetAlternate( ucDaddr, pxSetting->ucInterface, 0 );   /* zero bandwidth again */
        return -1;
    }

    return ehci_iso_open( ucDaddr, pxSetting->ucEndpoint, pxSetting->usMaxPacket, pxCallback, NULL );
}

bool xUsbAudioStart( uint8_t ucDaddr )
{
    uint32_t ulGeneration;
    bool xCurrent;
    int lReceive = -1;
    int lTransmit = -1;

    /* The connection this start belongs to. */
    taskENTER_CRITICAL();
    xCurrent = ( ucDaddr != 0U ) && ( ucDaddr == xUac.ucDaddr ) && !xUac.xRunning;
    ulGeneration = xUac.ulGeneration;
    taskEXIT_CRITICAL();

    if( !xCurrent )
    {
        return false;
    }

    xReceiveRing.ulHead = xReceiveRing.ulTail = 0;
    xReceiveRing.xHole = false;
    xTransmitRing.ulHead = xTransmitRing.ulTail = 0;
    xUac.ulTransmitPhase = 0;

    if( !xUac.xUac2 )
    {
        prvLogFeatureUnits( ucDaddr );
    }

    if( !xUac.xUac2 || prvUac2Clock48k( ucDaddr ) )
    {
        lTransmit = prvStartDirection( ucDaddr, &xUac.xTransmit, prvTransmitPacket );
        lReceive = prvStartDirection( ucDaddr, &xUac.xReceive, prvReceivePacket );
    }

    /* Commit, unless the device was removed (or replaced) meanwhile. */
    taskENTER_CRITICAL();
    xCurrent = ( xUac.ulGeneration == ulGeneration );

    if( xCurrent )
    {
        xUac.lReceiveStream = lReceive;
        xUac.lTransmitStream = lTransmit;
        xUac.xRunning = ( lReceive >= 0 ) || ( lTransmit >= 0 );
    }

    taskEXIT_CRITICAL();

    if( !xCurrent )
    {
        /* Only this task opens streams, so these are still the ones it
         * opened (prvClose may already have closed them: then a no-op). */
        ehci_iso_close( lReceive );
        ehci_iso_close( lTransmit );
        vRadioHostLog( "audio: device %u removed during start: start discarded\r\n", ucDaddr );
        return false;
    }

    vRadioHostLog( "audio: device %u UAC%u %s: receive %s (%u ch), transmit %s (%u ch), %u Hz\r\n", ucDaddr,
                   xUac.xUac2 ? 2U : 1U, xUac.xRunning ? "streaming" : "NOT started",
                   ( lReceive >= 0 ) ? "on" : "off", xUac.xReceive.ucChannels,
                   ( lTransmit >= 0 ) ? "on" : "off", xUac.xTransmit.ucChannels,
                   ( unsigned ) usbaudioSAMPLE_RATE );
    return xUac.xRunning;
}

void vUsbAudioStop( void )
{
    uint8_t ucDaddr;
    int lReceive;
    int lTransmit;

    taskENTER_CRITICAL();
    ucDaddr = xUac.ucDaddr;
    lReceive = xUac.lReceiveStream;
    lTransmit = xUac.lTransmitStream;
    xUac.xRunning = false;
    xUac.lReceiveStream = -1;
    xUac.lTransmitStream = -1;
    taskEXIT_CRITICAL();

    ehci_iso_close( lReceive );
    ehci_iso_close( lTransmit );

    if( ucDaddr != 0U )
    {
        /* Alternate setting 0: zero bandwidth. */
        if( xUac.xReceive.xValid )
        {
            ( void ) prvSetAlternate( ucDaddr, xUac.xReceive.ucInterface, 0 );
        }

        if( xUac.xTransmit.xValid )
        {
            ( void ) prvSetAlternate( ucDaddr, xUac.xTransmit.ucInterface, 0 );
        }
    }
}

uint8_t ucUsbAudioDevice( void )
{
    return xUac.ucDaddr;
}

void vUsbAudioSetNotify( UsbAudioNotify_t pxCallback )
{
    pxNotify = pxCallback;
}

/*-----------------------------------------------------------
 * RadioAudio_t.
 *----------------------------------------------------------*/

static bool prvIsRunning( void * pvAudio )
{
    ( void ) pvAudio;
    return xUac.xRunning;
}

/* 48000 only for a running stream, whose rate was verified at start; 0 when
 * there is none. */
static uint32_t prvSampleRate( void * pvAudio )
{
    ( void ) pvAudio;
    return xUac.xRunning ? usbaudioSAMPLE_RATE : 0U;
}

/* A read stops at a hole, so the samples on either side of it never come
 * back in one block. */
static uint32_t prvReadReceive( void * pvAudio,
                                int16_t * psSamples,
                                uint32_t ulMax )
{
    ReceiveRing_t * pxRing = &xReceiveRing;
    uint32_t ulTail = pxRing->ulTail;
    uint32_t ulCount = 0;

    ( void ) pvAudio;

    if( pxRing->xHole )
    {
        uacMEMORY_BARRIER();   /* ulHoleAt was written before xHole */
        const uint32_t ulBeforeHole = pxRing->ulHoleAt - ulTail;

        if( ulBeforeHole < ulMax )
        {
            ulMax = ulBeforeHole;
        }
    }

    while( ( ulCount < ulMax ) && ( ulTail != pxRing->ulHead ) )
    {
        psSamples[ ulCount++ ] = pxRing->sData[ ulTail & ( uacRX_RING_SAMPLES - 1U ) ];
        ulTail++;
    }

    uacMEMORY_BARRIER();
    pxRing->ulTail = ulTail;
    return ulCount;
}

/* True once per hole, when the reader has reached it: the next sample read
 * follows dropped ones.  Only the reader clears the flag; the interrupt sets
 * it only while it is clear. */
static bool prvReceiveHole( void * pvAudio )
{
    ReceiveRing_t * pxRing = &xReceiveRing;

    ( void ) pvAudio;

    if( !pxRing->xHole )
    {
        return false;
    }

    uacMEMORY_BARRIER();

    if( pxRing->ulTail != pxRing->ulHoleAt )
    {
        return false;
    }

    pxRing->xHole = false;
    return true;
}

static uint32_t prvTransmitSpace( void * pvAudio )
{
    ( void ) pvAudio;
    return uacTX_RING_SAMPLES - ( xTransmitRing.ulHead - xTransmitRing.ulTail );
}

static uint32_t prvWriteTransmit( void * pvAudio,
                                  const int16_t * psSamples,
                                  uint32_t ulCount )
{
    TransmitRing_t * pxRing = &xTransmitRing;
    uint32_t ulHead = pxRing->ulHead;
    const uint32_t ulSpace = prvTransmitSpace( pvAudio );

    if( ulCount > ulSpace )
    {
        ulCount = ulSpace;
    }

    for( uint32_t i = 0; i < ulCount; i++ )
    {
        pxRing->sData[ ulHead & ( uacTX_RING_SAMPLES - 1U ) ] = psSamples[ i ];
        ulHead++;
    }

    uacMEMORY_BARRIER();
    pxRing->ulHead = ulHead;
    return ulCount;
}

static void prvGetStats( void * pvAudio,
                         RadioAudioStats_t * pxStats )
{
    ehci_iso_stats_t xIn;
    ehci_iso_stats_t xOut;

    ( void ) pvAudio;
    ehci_iso_stats_get( xUac.lReceiveStream, &xIn );
    ehci_iso_stats_get( xUac.lTransmitStream, &xOut );
    pxStats->ulReceiveOverruns = xUac.ulReceiveOverruns;
    pxStats->ulTransmitUnderruns = xUac.ulTransmitUnderruns;
    pxStats->ulPacketErrors = xIn.errors + xOut.errors;
}

static const RadioAudioOps_t xUsbAudioOps =
{
    .pcName          = "USB audio (UAC1/UAC2)",
    .pxIsRunning     = prvIsRunning,
    .pxGetSampleRate = prvSampleRate,
    .pxReadReceive   = prvReadReceive,
    .pxReceiveHole   = prvReceiveHole,
    .pxWriteTransmit = prvWriteTransmit,
    .pxTransmitSpace = prvTransmitSpace,
    .pxGetStats      = prvGetStats,
};

void vUsbAudioLogStats( void )
{
    ehci_iso_stats_t xIn = { 0 };
    ehci_iso_stats_t xOut = { 0 };

    if( !xUac.xRunning )
    {
        return;
    }

    ehci_iso_stats_get( xUac.lReceiveStream, &xIn );
    ehci_iso_stats_get( xUac.lTransmitStream, &xOut );
    vRadioHostLog( "audio: in %u packets %u bytes %u errors, out %u packets %u bytes %u errors, overruns %u, underruns %u\r\n",
                   ( unsigned ) xIn.packets, ( unsigned ) xIn.bytes, ( unsigned ) xIn.errors, ( unsigned ) xOut.packets,
                   ( unsigned ) xOut.bytes, ( unsigned ) xOut.errors, ( unsigned ) xUac.ulReceiveOverruns,
                   ( unsigned ) xUac.ulTransmitUnderruns );
}

bool xUsbAudioCanTransmit( void )
{
    return xUac.xRunning && ( xUac.lTransmitStream >= 0 );
}

RadioAudio_t xUsbAudioGetRadioAudio( void )
{
    const RadioAudio_t xAudio = { &xUsbAudioOps, NULL };

    return xAudio;
}

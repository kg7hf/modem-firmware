/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * TinyUSB host callbacks: the enumeration log, and the serial bridges handed
 * to the radio service.  The role runs the host stack (a task calling
 * tuh_task() or tuh_task_ext(), and the EHCI interrupt); everything it reports
 * lands here.
 */

#include <stdint.h>

#include "tusb.h"
#include "radio_host_port.h"
#include "radio.h"

void tuh_mount_cb( uint8_t daddr )
{
    uint16_t usVID = 0;
    uint16_t usPID = 0;
    tusb_speed_t xSpeed = tuh_speed_get( daddr );

    ( void ) tuh_vid_pid_get( daddr, &usVID, &usPID );
    vRadioHostLog( "USBH: device %u attached: %04x:%04x, %s speed\r\n", ( unsigned ) daddr,
                   ( unsigned ) usVID, ( unsigned ) usPID,
                   ( xSpeed == TUSB_SPEED_HIGH ) ? "high" : ( xSpeed == TUSB_SPEED_FULL ) ? "full" : "low" );
}

void tuh_umount_cb( uint8_t daddr )
{
    vRadioHostLog( "USBH: device %u removed\r\n", ( unsigned ) daddr );
}

void tuh_cdc_mount_cb( uint8_t idx )
{
    tuh_itf_info_t xInfo;

    if( tuh_cdc_itf_get_info( idx, &xInfo ) )
    {
        vRadioHostLog( "USBH: serial port %u mounted (device %u, interface %u)\r\n", ( unsigned ) idx,
                       ( unsigned ) xInfo.daddr, ( unsigned ) xInfo.desc.bInterfaceNumber );
    }

    vRadioSerialMounted( idx );   /* the radio service identifies and configures it */
}

void tuh_cdc_umount_cb( uint8_t idx )
{
    vRadioHostLog( "USBH: serial port %u unmounted\r\n", ( unsigned ) idx );
    vRadioSerialUnmounted( idx );
}

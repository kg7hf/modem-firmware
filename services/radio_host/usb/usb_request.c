/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * Bounded USB control requests.  See usb_request.h.
 */

#include "FreeRTOS.h"
#include "semphr.h"

#include "radio_host_port.h"
#include "usb_request.h"

static SemaphoreHandle_t xDone;
static volatile uintptr_t xCurrentToken;
static volatile xfer_result_t xCurrentResult;

void vUsbRequestInit( void )
{
    if( xDone == NULL )
    {
        xDone = xSemaphoreCreateBinary();
        configASSERT( xDone != NULL );
    }
}

uintptr_t xUsbRequestBegin( void )
{
    /* A stale give from a request that already timed out. */
    ( void ) xSemaphoreTake( xDone, 0 );

    taskENTER_CRITICAL();
    xCurrentToken = xCurrentToken + 1U;

    if( xCurrentToken == 0U )
    {
        xCurrentToken = 1U;   /* 0 is never a live token */
    }

    xCurrentResult = XFER_RESULT_INVALID;
    taskEXIT_CRITICAL();

    return xCurrentToken;
}

/* In the USB host task. */
void vUsbRequestComplete( tuh_xfer_t * pxXfer )
{
    bool xMine;

    taskENTER_CRITICAL();
    xMine = ( pxXfer->user_data == xCurrentToken );

    if( xMine )
    {
        xCurrentResult = pxXfer->result;
    }

    taskEXIT_CRITICAL();

    if( xMine )
    {
        ( void ) xSemaphoreGive( xDone );
    }
}

bool xUsbRequestWait( bool xStarted,
                      uintptr_t xToken,
                      uint32_t ulTimeoutMs,
                      xfer_result_t * pxResult )
{
    xfer_result_t xResult = XFER_RESULT_FAILED;

    if( xStarted )
    {
        if( xSemaphoreTake( xDone, pdMS_TO_TICKS( ulTimeoutMs ) ) == pdPASS )
        {
            xResult = xCurrentResult;
        }
        else
        {
            xResult = XFER_RESULT_TIMEOUT;
            vRadioHostLog( "USBH: control request timed out after %u ms\r\n", ( unsigned ) ulTimeoutMs );
        }
    }

    /* Retire the token: a completion arriving now is ignored. */
    taskENTER_CRITICAL();

    if( xCurrentToken == xToken )
    {
        xCurrentToken = xToken + 1U;
    }

    taskEXIT_CRITICAL();

    if( pxResult != NULL )
    {
        *pxResult = xResult;
    }

    return xResult == XFER_RESULT_SUCCESS;
}

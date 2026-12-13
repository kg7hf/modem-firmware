/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * M4 log: printf into the shared ring in the boot hand-off block; the M7
 * copies it to the console (LPUART1).  Safe from tasks, from interrupt
 * handlers and before the scheduler starts.  When the ring is full the
 * text is dropped and counted.
 *
 * Platform-internal C API: roles print through hal::console (hal_cm4.cpp
 * binds it to these functions).
 */

#ifndef M4_LOG_H
#define M4_LOG_H

#include <stdarg.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void vM4LogWrite( const char * pcText,
                  uint32_t ulLength );
void vM4LogPutString( const char * pcString );
void vM4LogPrintf( const char * pcFormat,
                   ... ) __attribute__( ( format( printf, 1, 2 ) ) );
void vM4LogVPrintf( const char * pcFormat,
                    va_list xArgs );

#ifdef __cplusplus
}
#endif

#endif /* M4_LOG_H */

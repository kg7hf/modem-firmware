/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later AND MIT
 * Portions Copyright (C) 2026 CORTEX_A7_STM32MP157_DK_GCC demo contributors.
 * The local demo MIT notice is retained in third_party/notices/A7-demo-MIT.txt.
 */

/*
 * Polled console on UART4, the ST-LINK virtual COM port (115200 8N1).
 */

#ifndef CONSOLE_H
#define CONSOLE_H

#include <stdarg.h>
#include <stdint.h>

/* The kernel clock is hsi_ker_ck, so the console does not depend on the PLL
 * set-up. */
void vConsoleInit( uint32_t ulBaudRate );

void vConsolePutChar( char cChar );
void vConsolePutString( const char * pcString );

/* One received character (0-255), or -1 if none is waiting.  Polled: the
 * UART holds one character, so call it often enough (stage 1's update
 * mode). */
int32_t lConsoleGetChar( void );

/* Small printf: %c %s %d %i %u %x %X %p %%, optional '-' or '0' flag, field
 * width, 'l' modifier.  No floating point.  Safe before the scheduler starts
 * and in fault handlers.
 *
 * Records from several tasks do not interleave: vConsolePrintf(),
 * vConsoleVPrintf() and vConsolePutString() each hold the console lock for
 * their whole output, and a caller that builds one record from several
 * calls (the M4 log relay) holds it around them with ulConsoleLock() /
 * vConsoleUnlock() (nesting is allowed).  vConsolePutChar() alone is not
 * locked.
 *
 * The lock is supplied by an image that runs FreeRTOS (console_lock.c, core
 * 0) through two weak hooks; elsewhere (the SD card writer), and in fault,
 * interrupt or pre-scheduler context, it is a no-op and output goes
 * straight out. */
void vConsolePrintf( const char * pcFormat,
                     ... ) __attribute__( ( format( printf, 1, 2 ) ) );
void vConsoleVPrintf( const char * pcFormat,
                      va_list xArgs );

/* Returns a token for vConsoleUnlock(): 0 when no lock was taken. */
uint32_t ulConsoleLock( void );
void vConsoleUnlock( uint32_t ulTaken );

/* The hooks behind them (weak no-ops in console.c). */
uint32_t ulConsoleLockHook( void );
void vConsoleUnlockHook( uint32_t ulTaken );

#endif /* CONSOLE_H */

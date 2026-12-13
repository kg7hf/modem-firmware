/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * The console lock for an image that runs FreeRTOS (see console.h).
 */

#ifndef CONSOLE_LOCK_H
#define CONSOLE_LOCK_H

/* Create the lock: in main(), before the first task is created. */
void vConsoleLockInit( void );

#endif /* CONSOLE_LOCK_H */

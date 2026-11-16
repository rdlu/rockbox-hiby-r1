/***************************************************************************
 *             __________               __   ___.                  
 *   Open      \______   \ ____   ____ |  | _\_ |__   _______  ___  
 *   Source     |       _//  _ \_/ ___\|  |/ /| __ \ /  _ \  \/  /  
 *   Jukebox    |    |   (  <_> )  \___|    < | \_\ (  <_> > <  <   
 *   Firmware   |____|_  /\____/ \___  >__|_ \|___  /\____/__/\_ \  
 *                     \/            \/     \/    \/            \/ 
 *
 * Copyright (C) 2010 by Thomas Martitz
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 *
 * This software is distributed on an "AS IS" basis, WITHOUT WARRANTY OF ANY
 * KIND, either express or implied.
 *
 ****************************************************************************/

#ifndef __KERNEL_UNIX_H__
#define __KERNEL_UNIX_H__

/* interrupt emulation incomplete, doesn't seem needed so far */
#define disable_irq()
#define enable_irq()
#define disable_irq_save() 0
#define restore_irq(level) (void)level

void wait_for_interrupt(void);
void interrupt(void);

#if defined(HIBY_LINUX)
/* The kernel's sleep() is exported from the executable, so a shared library
 * calling POSIX sleep(seconds) from its own thread (the vendor bluealsa PCM
 * plugin's IO thread does) lands in the Rockbox sleep() and runs the
 * scheduler on a foreign OS thread: corrupted thread lists, wfi_mtx left
 * owned by a dead thread, jumps into data. Serve those callers with a real
 * POSIX sleep instead. Returns nonzero if it handled the call. */
int kernel_unix_foreign_sleep(unsigned seconds);
#define SLEEP_KERNEL_HOOK(ticks) kernel_unix_foreign_sleep(ticks)
#endif

#endif /* __KERNEL_UNIX_H__ */

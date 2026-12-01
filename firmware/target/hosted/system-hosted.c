/***************************************************************************
 *             __________               __   ___.
 *   Open      \______   \ ____   ____ |  | _\_ |__   _______  ___
 *   Source     |       _//  _ \_/ ___\|  |/ /| __ \ /  _ \  \/  /
 *   Jukebox    |    |   (  <_> )  \___|    < | \_\ (  <_> > <  <
 *   Firmware   |____|_  /\____/ \___  >__|_ \|___  /\____/__/\_ \
 *                     \/            \/     \/    \/            \/
 *
 * Copyright (C) 2017 Marcin Bukat
 * Copyright (C) 2016 Amaury Pouly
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
#include <unistd.h>
#include <signal.h>
#include <string.h>
#include <ucontext.h>
#include <backtrace.h>

#include "system.h"
#include "mv.h"
#include "font.h"
#include "power.h"
#include "button.h"
#include "button-devinput.h"
#include "backlight-target.h"
#include "lcd.h"
#include "filesystem-hosted.h"
#include "logf.h"
#if defined(HIBY_LINUX)
#include "kernel.h"
#include "powermgmt.h"
#endif

/* to make thread-internal.h happy */
uintptr_t *stackbegin;
uintptr_t *stackend;

/* forward-declare */
bool os_file_exists(const char *ospath);

#if defined(HIBY_LINUX)
/* Ask BusyBox init to power off (SIGUSR2) or reboot (SIGTERM), which is all
 * /sbin/poweroff and /sbin/reboot do. system() would have to fork the whole
 * Rockbox process first, and that fails under memory pressure (no swap):
 * the player then sat with the screen off forever until a hard reset cut
 * power with the SD card still mounted. init also SIGTERMs every process on
 * the way down; ignore it, or sig_handler shows a crash screen and reboots. */
static void hiby_init_signal(int sig, const char *fallback)
{
    signal(SIGTERM, SIG_IGN);
    if (kill(1, sig) != 0)
        system(fallback);
}
#endif

#if defined(HIBY_LINUX)
/* SIGINT asks Rockbox to quit cleanly: run the normal shutdown (resume
 * info, settings, playlist and database files are saved and closed), then
 * exit instead of powering off. Meant for host tools that need the SD card,
 * e.g. to unmount it, and for Ctrl-C when running Rockbox by hand.
 *
 * The handler only sets a flag: it may run on any OS thread (Bluetooth and
 * USB-DAC helpers included), where no Rockbox call is safe. A tick task
 * then starts the shutdown, the same way the button driver posts events. */
static volatile sig_atomic_t quit_requested = 0;

static void quit_sig_handler(int sig)
{
    (void)sig;
    quit_requested = 1;
}

static void quit_tick_task(void)
{
    static long next_try = 0;

    if (!quit_requested || TIME_BEFORE(current_tick, next_try))
        return;

    /* The database can refuse a shutdown while it is busy; keep asking.
     * sys_poweroff() also arms the 20 s forced-shutdown fallback. */
    next_try = current_tick + 3*HZ;
    sys_poweroff();
}
#endif /* HIBY_LINUX */

static void sig_handler(int sig, siginfo_t *siginfo, void *context)
{
    /* safe guard variable - we call backtrace() only on first
     * UIE call. This prevent endless loop if backtrace() touches
     * memory regions which cause abort
     */
    static bool triggered = false;

    lcd_set_backdrop(NULL);
    lcd_set_drawinfo(DRMODE_SOLID, LCD_BLACK, LCD_WHITE);
    unsigned line = 0;

    lcd_setfont(FONT_SYSFIXED);
    lcd_set_viewport(NULL);
    lcd_clear_display();

    /* get context info */
    ucontext_t *uc = (ucontext_t *)context;
    unsigned long pc = uc->uc_mcontext.pc;
    unsigned long sp = uc->uc_mcontext.gregs[29];

    lcd_putsf(0, line++, "%s at %08lx", strsignal(sig), pc);

    if(sig == SIGILL || sig == SIGFPE || sig == SIGSEGV || sig == SIGBUS || sig == SIGTRAP) {
        lcd_putsf(0, line++, "address %p", siginfo->si_addr);
    }

    if(!triggered)
    {
        triggered = true;
        rb_backtrace(pc, sp, &line);
    }

#ifdef ROCKBOX_HAS_LOGF
    lcd_putsf(0, line++, "logf:");
    logf_panic_dump(&line);
#endif

    lcd_update();

    system_exception_wait(); /* If this returns, try to reboot */
    system_reboot();
    while (1) {
        // Make sure we're not throttling the cpu
        usleep(1000);
    }
}

void power_off(void)
{
    backlight_hw_off();
    button_close_device();
    sync();
#if defined(HIBY_LINUX)
    /* Quit requested by SIGINT: everything is saved, so just leave. Use
     * _exit(): exit() would run library destructors, and closing the
     * vendor Bluetooth libraries can hang. */
    if (quit_requested)
        _exit(0);
    hiby_init_signal(SIGUSR2, "/sbin/poweroff");
#else
    system("/sbin/poweroff");
#endif
    while (1) {
        // Make sure we're not throttling the cpu
        usleep(1000);
    }
}

void system_init(void)
{
    int *s;
    /* fake stack, to make thread-internal.h happy */
    stackbegin = stackend = (uintptr_t*)&s;
   /* catch some signals for easier debugging */
    struct sigaction sa;
    sigfillset(&sa.sa_mask);
    sa.sa_flags = SA_SIGINFO;
    sa.sa_sigaction = &sig_handler;
    sigaction(SIGILL, &sa, NULL);
    sigaction(SIGABRT, &sa, NULL);
    sigaction(SIGFPE, &sa, NULL);
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGPIPE, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGBUS, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);

#if defined(HIBY_LINUX)
    struct sigaction quit_sa;
    memset(&quit_sa, 0, sizeof(quit_sa));
    sigemptyset(&quit_sa.sa_mask);
    quit_sa.sa_handler = quit_sig_handler;
    quit_sa.sa_flags = SA_RESTART;
    sigaction(SIGINT, &quit_sa, NULL);
    tick_add_task(quit_tick_task);
#endif
}

void system_reboot(void)
{
    backlight_hw_off();
#if defined(HIBY_LINUX)
    sync();
    hiby_init_signal(SIGTERM, "/sbin/reboot");
#else
    system("/sbin/reboot");
#endif
    while (1) {
        // Make sure we're not throttling the cpu
        usleep(1000);
    }
}

void system_exception_wait(void)
{
    backlight_hw_on();
    backlight_hw_brightness(DEFAULT_BRIGHTNESS_SETTING);
    /* wait until button press and release */
#ifdef HAVE_BUTTON_DATA
    int bdata;
#define BDATA &bdata
#else
#define BDATA
#endif
    while(button_read_device(BDATA) != 0) {}
    while(button_read_device(BDATA) == 0) {}
    while(button_read_device(BDATA) != 0) {}
    while(button_read_device(BDATA) == 0) {}
}

bool hostfs_removable(IF_MD_NONVOID(int drive))
{
#ifdef HAVE_MULTIDRIVE
    if (drive > 0)
        return true;
    else
#endif
#ifdef HAVE_HOTSWAP_STORAGE_AS_MAIN
        return true;
#else
        return false; /* internal: always present */
#endif
}

bool hostfs_present(IF_MD_NONVOID(int drive))
{
#ifdef HAVE_MULTIDRIVE
    if (drive > 0)
#if defined(MULTIDRIVE_DEV)
        return os_file_exists(MULTIDRIVE_DEV);
#else
        return true; // FIXME?
#endif
    else
#endif
#ifdef HAVE_HOTSWAP_STORAGE_AS_MAIN
        return os_file_exists(ROOTDRIVE_DEV);
#else
        return true; /* internal: always present */
#endif
}

#ifdef HAVE_MULTIDRIVE
int volume_drive(int drive)
{
    return drive;
}
#endif /* HAVE_MULTIDRIVE */

#ifdef CONFIG_STORAGE_MULTI
int hostfs_driver_type(int drive)
{
#if (CONFIG_STORAGE & STORAGE_USB)
    return drive > 0 ? STORAGE_USB_NUM : STORAGE_HOSTFS_NUM;
#else
    return drive > 0 ? STORAGE_SD_NUM : STORAGE_HOSTFS_NUM;
#endif
}
#endif /* CONFIG_STORAGE_MULTI */

int hostfs_init(void)
{
    return 0;
}

int hostfs_flush(void)
{
    sync();
    return 0;
}

#ifdef HAVE_HOTSWAP
bool volume_removable(int volume)
{
    /* don't support more than one partition yet, so volume == drive */
    return hostfs_removable(volume);
}

bool volume_present(int volume)
{
    /* don't support more than one partition yet, so volume == drive */
    return hostfs_present(volume);
}
#endif

int volume_partition(int volume)
{
    (void)volume;
    /* Hosted only implement a single parition per "drive" */
    return 0;
}

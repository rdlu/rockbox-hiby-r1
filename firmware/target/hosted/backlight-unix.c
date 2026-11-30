/***************************************************************************
 *             __________               __   ___
 *   Open      \______   \ ____   ____ |  | _\_ |__   _______  ___
 *   Source     |       _//  _ \_/ ___\|  |/ /| __ \ /  _ \  \/  /
 *   Jukebox    |    |   (  <_> )  \___|    < | \_\ (  <_> > <  <
 *   Firmware   |____|_  /\____/ \___  >__|_ \|___  /\____/__/\_ \
 *                     \/            \/     \/    \/            \/
 *
 * Copyright (C) 2017 Marcin Bukat
 * Copyright (C) 2019 by Roman Stolyarov
 * Copyright (C) 2025 by Melissa Autumn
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
#include <sys/types.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <stdbool.h>
#include <unistd.h>
#include <string.h>
#include <stdio.h>
#include "config.h"
#include "backlight-target.h"
#include "sysfs.h"
#include "panic.h"
#include "lcd.h"

#if defined(BACKLIGHT_HIBY)
#include <pthread.h>
#include <signal.h>
#include <errno.h>
#endif

#if defined(BACKLIGHT_RG_NANO)
static const char * const sysfs_bl_brightness =
    "/sys/class/backlight/backlight/brightness";

static const char * const sysfs_bl_power =
    "/sys/class/backlight/backlight/bl_power";
#elif defined(BACKLIGHT_HIBY)
static const char * const sysfs_bl_brightness =
    "/sys/class/backlight/backlight_pwm0/brightness";

static const char * const sysfs_bl_power =
    /* Framebuffer powers off both touch (if available) and screen */
    "/sys/class/graphics/fb0/blank";

#else
static const char * const sysfs_bl_brightness =
    "/sys/class/backlight/pwm-backlight.0/brightness";

static const char * const sysfs_bl_power =
    "/sys/class/backlight/pwm-backlight.0/bl_power";
#endif

#if defined(BACKLIGHT_HIBY)
/* Blanking fb0 runs the panel's power sequence in the kernel and the
 * write doesn't return for longer than the ALSA buffer lasts. ALSA is
 * pumped from the main thread (SIGIO), so a blocking write there
 * underruns playback each time the screen turns on or off. Hand the
 * sysfs writes to a worker; it only does plain file I/O, never calls
 * into the Rockbox kernel, and keeps every signal blocked. */
static pthread_mutex_t bl_mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t bl_cond = PTHREAD_COND_INITIALIZER;
static bool bl_worker_started = false;
static int bl_pending_power = -1;
static int bl_pending_brightness = -1;
/* A power write is queued or running; the fb lock is held through it */
static bool bl_power_busy = false;
static bool bl_pan_deferred = false;

extern void lcd_linuxfb_pan(void);

/* Called from lcd-linuxfb's redraw(): FBIOPAN_DISPLAY waits on the
 * same kernel lock as the blank write, so while one is in flight
 * leave the pan to the worker instead of blocking the main thread. */
bool backlight_hw_defer_pan(void)
{
    bool defer = false;
    pthread_mutex_lock(&bl_mtx);
    if (bl_power_busy) {
        bl_pan_deferred = true;
        defer = true;
    }
    pthread_mutex_unlock(&bl_mtx);
    return defer;
}

static void bl_write_int(const char *path, int value)
{
    char buf[16];
    int len = snprintf(buf, sizeof(buf), "%d", value);
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0)
        return;
    while (write(fd, buf, len) < 0 && errno == EINTR)
        ;
    close(fd);
}

static void *bl_worker(void *arg)
{
    (void)arg;
    pthread_mutex_lock(&bl_mtx);
    for (;;) {
        while (bl_pending_power < 0 && bl_pending_brightness < 0)
            pthread_cond_wait(&bl_cond, &bl_mtx);

        int power = bl_pending_power;
        int brightness = bl_pending_brightness;
        bl_pending_power = -1;
        bl_pending_brightness = -1;
        pthread_mutex_unlock(&bl_mtx);

        if (power >= 0)
            bl_write_int(sysfs_bl_power, power);
        if (brightness >= 0)
            bl_write_int(sysfs_bl_brightness, brightness);

        pthread_mutex_lock(&bl_mtx);
        if (power >= 0 && bl_pending_power < 0) {
            bool pan = bl_pan_deferred;
            bl_power_busy = false;
            bl_pan_deferred = false;
            if (pan) {
                pthread_mutex_unlock(&bl_mtx);
                lcd_linuxfb_pan();
                pthread_mutex_lock(&bl_mtx);
            }
        }
    }
    return NULL;
}

static bool bl_start_worker(void)
{
    if (bl_worker_started)
        return true;

    sigset_t all, old;
    sigfillset(&all);
    pthread_sigmask(SIG_SETMASK, &all, &old);

    pthread_t thread;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&attr, 64 * 1024);
    bl_worker_started = pthread_create(&thread, &attr, bl_worker, NULL) == 0;
    pthread_attr_destroy(&attr);

    pthread_sigmask(SIG_SETMASK, &old, NULL);
    return bl_worker_started;
}

static void bl_set_power(int value)
{
    if (!bl_start_worker()) {
        sysfs_set_int(sysfs_bl_power, value);
        return;
    }
    pthread_mutex_lock(&bl_mtx);
    bl_pending_power = value;
    bl_power_busy = true;
    pthread_cond_signal(&bl_cond);
    pthread_mutex_unlock(&bl_mtx);
}

static void bl_set_brightness(int value)
{
    if (!bl_start_worker()) {
        sysfs_set_int(sysfs_bl_brightness, value);
        return;
    }
    pthread_mutex_lock(&bl_mtx);
    bl_pending_brightness = value;
    pthread_cond_signal(&bl_cond);
    pthread_mutex_unlock(&bl_mtx);
}
#else
static void bl_set_power(int value)
{
    sysfs_set_int(sysfs_bl_power, value);
}

static void bl_set_brightness(int value)
{
    sysfs_set_int(sysfs_bl_brightness, value);
}
#endif

bool backlight_hw_init(void)
{
    backlight_hw_on();
    backlight_hw_brightness(DEFAULT_BRIGHTNESS_SETTING);
#ifdef HAVE_BUTTON_LIGHT
    buttonlight_hw_on();
#ifdef HAVE_BUTTONLIGHT_BRIGHTNESS
    buttonlight_hw_brightness(DEFAULT_BRIGHTNESS_SETTING);
#endif
#endif
    return true;
}

static int last_bl = -1;

/* Ref: https://www.kernel.org/doc/html/latest/gpu/backlight.html#c.backlight_properties */
#define BACKLIGHT_POWER_ON 0
#define BACKLIGHT_POWER_REDUCED 1
#define BACKLIGHT_POWER_OFF 4

void backlight_hw_on(void)
{
    if (last_bl != BACKLIGHT_POWER_ON) {
#ifdef HAVE_LCD_ENABLE
        lcd_enable(true);
#endif
        last_bl = BACKLIGHT_POWER_ON;
        bl_set_power(last_bl);
    }
}

void backlight_hw_off(void)
{
    if (last_bl != BACKLIGHT_POWER_REDUCED) {
        last_bl = BACKLIGHT_POWER_REDUCED;
        bl_set_power(last_bl);
#ifdef HAVE_LCD_ENABLE
        lcd_enable(false);
#endif
    }
}

void backlight_hw_brightness(int brightness)
{
    /* cap range, just in case */
    if (brightness > MAX_BRIGHTNESS_SETTING)
        brightness = MAX_BRIGHTNESS_SETTING;
    if (brightness < MIN_BRIGHTNESS_SETTING)
        brightness = MIN_BRIGHTNESS_SETTING;

    bl_set_brightness(brightness);
}

#ifdef HAVE_LCD_SLEEP
void lcd_awake(void)
{
    /* Nothing to do */
}

void lcd_sleep(void)
{
    if (last_bl != BACKLIGHT_POWER_OFF) {
        last_bl = BACKLIGHT_POWER_OFF;
        bl_set_power(last_bl);
#ifdef HAVE_LCD_ENABLE
        lcd_enable(false);
#endif
    }
}
#endif

/***************************************************************************
 *             __________               __   ___.
 *   Open      \______   \ ____   ____ |  | _\_ |__   _______  ___
 *   Source     |       _//  _ \_/ ___\|  |/ /| __ \ /  _ \  \/  /
 *   Jukebox    |    |   (  <_> )  \___|    < | \_\ (  <_> > <  <
 *   Firmware   |____|_  /\____/ \___  >__|_ \|___  /\____/__/\_ \
 *                     \/            \/     \/    \/            \/
 *
 * Copyright (C) 2026 Krish Paul
 * Copyright (C) 2026 Rodrigo Dlugokenski
 *
 * HiBy-specific hooks for the shared hosted ALSA backend.
 *
 * This header is included directly by pcm-alsa.c so the poll-thread
 * scheduler can reuse the shared pump logic without forking the backend.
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

#ifndef PCM_ALSA_HIBY_HOOKS_H
#define PCM_ALSA_HIBY_HOOKS_H

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "pcm-alsa-hiby.h"

static void open_hwdev(const char *device, snd_pcm_stream_t mode);
static int set_hwparams(snd_pcm_t *handle, unsigned long sampr);
static int set_swparams(snd_pcm_t *handle);
static void pcm_pump_locked(snd_pcm_t *handle);
static void hiby_pcm_lock(void);
static void hiby_pcm_unlock(void);

static pthread_t hiby_pcm_poll_thread;
static volatile bool hiby_pcm_poll_thread_stop = false;
static bool hiby_pcm_poll_thread_running = false;
static bool hiby_pcm_mutex_initialized = false;
static unsigned int hiby_pcm_poll_interval_us = 10000;

static void hiby_pcm_mutex_init_once(void)
{
    pthread_mutexattr_t attr;

    if (hiby_pcm_mutex_initialized)
        return;

    pthread_mutexattr_init(&attr);
    pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&pcm_mtx, &attr);
    pthread_mutexattr_destroy(&attr);
    hiby_pcm_mutex_initialized = true;
}

static bool hiby_pcm_bt_active(void)
{
    const char *device = current_alsa_device ? current_alsa_device : playback_dev;
    return hiby_pcm_is_bluealsa_device(device);
}

static bool hiby_pcm_params_ready(void)
{
    return period_size > 0 && buffer_size > 0 && frames != NULL;
}

/*
 * Lost-device tracking for bluealsa routes.
 *
 * When the A2DP sink goes away (headphones switched off, out of range) the
 * bluealsa PCM can't be recovered, but snd_pcm_recover()/prepare() keep
 * "succeeding" and every pass accepts a full buffer of audio that goes
 * nowhere. Pumping that from the poll thread drains pcmbuf many times
 * faster than real time and floods the playback callbacks, which races the
 * Rockbox scheduler (double wait-queue removal -> NULL deref in
 * lld_remove()). Once the route is lost, stop feeding it entirely and let
 * the Bluetooth monitor move playback back to the local output.
 */
static volatile bool hiby_pcm_dev_lost = false;
static unsigned int hiby_pcm_xrun_burst = 0;
static struct timespec hiby_pcm_xrun_window;

static void hiby_pcm_mark_lost(const char *why, int err)
{
    if (hiby_pcm_dev_lost || !hiby_pcm_bt_active())
        return;

    hiby_pcm_dev_lost = true;
    fprintf(stderr, "[pcm-alsa] bluetooth route lost (%s: %s)\n",
            why, err ? snd_strerror(err) : "-");
}

static void hiby_pcm_reset_lost(void)
{
    hiby_pcm_dev_lost = false;
    hiby_pcm_xrun_burst = 0;
}

/* True when a bluealsa route underruns repeatedly within one second; a dead
 * sink keeps XRUNning straight after every recovery. */
static bool hiby_pcm_xrun_storm(void)
{
    struct timespec now;
    long elapsed_ms;

    if (!hiby_pcm_bt_active())
        return false;

    clock_gettime(CLOCK_MONOTONIC, &now);
    elapsed_ms = (now.tv_sec - hiby_pcm_xrun_window.tv_sec) * 1000L +
                 (now.tv_nsec - hiby_pcm_xrun_window.tv_nsec) / 1000000L;
    if (hiby_pcm_xrun_burst == 0 || elapsed_ms > 1000)
    {
        hiby_pcm_xrun_window = now;
        hiby_pcm_xrun_burst = 0;
    }

    return ++hiby_pcm_xrun_burst >= 4;
}

/* Stop the stream without blocking on a dead device: draining a
 * disconnected bluealsa PCM can wait forever. */
static int hiby_pcm_stop_stream(snd_pcm_t *pcm)
{
    if (hiby_pcm_dev_lost ||
        snd_pcm_state(pcm) == SND_PCM_STATE_DISCONNECTED)
        return snd_pcm_drop(pcm);

    return snd_pcm_drain(pcm);
}

bool pcm_alsa_hiby_device_lost(void)
{
    return hiby_pcm_dev_lost && hiby_pcm_bt_active();
}

/* Called by the bluetooth monitor when bluealsa dropped the sink, before it
 * pauses playback, so the pause doesn't drain a dead device. */
void pcm_alsa_hiby_mark_route_lost(void)
{
    hiby_pcm_mark_lost("sink gone", 0);
}

static void *hiby_pcm_close_thread_fn(void *arg)
{
    snd_pcm_close((snd_pcm_t *)arg);
    return NULL;
}

/*
 * Close a bluealsa handle off the Rockbox thread.
 *
 * The vendor bluealsa 4.1.1 plugin's hw_free cancels and joins its IO thread
 * while holding the plugin mutex; when the sink is gone that IO thread is
 * parked in a cond wait and needs the same mutex to unwind, so
 * snd_pcm_close() never returns. Doing it on a detached thread means a
 * deadlocked close only strands that helper (and the plugin's IO thread),
 * never Rockbox. Returns false if the caller must close synchronously.
 */
static bool hiby_pcm_close_async(snd_pcm_t *pcm)
{
    pthread_t thread;
    pthread_attr_t attr;
    int err;

    if (!hiby_pcm_bt_active())
        return false;

    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    err = pthread_create(&thread, &attr, hiby_pcm_close_thread_fn, pcm);
    pthread_attr_destroy(&attr);

    return err == 0;
}

int pcm_alsa_switch_playback_device(const char *device)
{
    int rc;

    if (!device || !*device)
        return -1;

    playback_dev = device;
    if (!handle)
        return 0;

    hiby_pcm_mutex_init_once();
    hiby_pcm_lock();
    /* open_hwdev() resets last_sample_rate on a real reopen; re-apply the
     * previously configured rate on the new device (upstream replaced
     * pcm_dma_apply_settings_nolock() with the sink_set_freq API, which
     * skips the reconfigure when the rate is unchanged) */
    unsigned int prev_rate = last_sample_rate;
    open_hwdev(playback_dev, SND_PCM_STREAM_PLAYBACK);
    if (prev_rate != 0 && handle && last_sample_rate != prev_rate)
    {
        set_hwparams(handle, prev_rate);
        set_swparams(handle);
        last_sample_rate = prev_rate;
    }
    rc = (current_alsa_device == playback_dev) ? 0 : -1;
    hiby_pcm_unlock();
    return rc;
}

static bool hiby_pcm_keep_hwdev(const char *device, snd_pcm_stream_t mode)
{
    if (!(handle && device == current_alsa_device
#ifdef HAVE_RECORDING
          && current_alsa_mode == mode
#endif
         ))
    {
        return false;
    }

    return snd_pcm_state(handle) != SND_PCM_STATE_DISCONNECTED;
}

static void hiby_pcm_stop_poll_thread(void)
{
    if (!hiby_pcm_poll_thread_running)
        return;

    hiby_pcm_poll_thread_stop = true;
    pthread_join(hiby_pcm_poll_thread, NULL);
    hiby_pcm_poll_thread_running = false;
}

/*
 * The pump must run on Rockbox's main OS thread.
 *
 * Every Rockbox thread is a coroutine on that one OS thread, and the kernel
 * (queues, wait lists, the idle wait on wfi_mtx) has no locking against
 * other OS threads. Upstream gets "interrupt" semantics from an ALSA async
 * SIGIO handler, but bluealsa (ioplug) doesn't support async handlers. So
 * the poll thread is only a timer: it raises SIGIO at the main thread and
 * the handler pumps there, like upstream's async_callback. Pumping directly
 * from the poll thread raced the scheduler (NULL deref in lld_remove(), and
 * a dead thread left owning wfi_mtx -> whole UI frozen).
 */
static pthread_t hiby_pcm_main_thread;
static bool hiby_pcm_signal_ready = false;
/* >0 while the main thread holds pcm_mtx (it's recursive, so trylock from
 * the handler would succeed and pump mid-reconfigure) */
static volatile int hiby_pcm_lock_depth = 0;

static void hiby_pcm_lock(void)
{
    pthread_mutex_lock(&pcm_mtx);
    hiby_pcm_lock_depth++;
}

static void hiby_pcm_unlock(void)
{
    hiby_pcm_lock_depth--;
    pthread_mutex_unlock(&pcm_mtx);
}

static void hiby_pcm_sigio_handler(int sig)
{
    (void)sig;

    if (!handle || hiby_pcm_lock_depth > 0)
        return;

    if (pthread_mutex_trylock(&pcm_mtx) != 0)
        return;

    pcm_pump_locked(handle);
    pthread_mutex_unlock(&pcm_mtx);
}

static void hiby_pcm_signal_init_once(void)
{
    struct sigaction sa;
    stack_t ss;

    if (hiby_pcm_signal_ready)
        return;

    /* called from open_hwdev(), i.e. on the main OS thread */
    hiby_pcm_main_thread = pthread_self();

    ss.ss_sp = signal_stack;
    ss.ss_size = sizeof(signal_stack);
    ss.ss_flags = 0;
    if (sigaltstack(&ss, NULL) < 0)
        panicf("Unable to install alternative signal stack: %s", strerror(errno));

    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = hiby_pcm_sigio_handler;
    sigfillset(&sa.sa_mask);
    sa.sa_flags = SA_RESTART | SA_ONSTACK;
    if (sigaction(SIGIO, &sa, NULL) < 0)
        panicf("Unable to install SIGIO handler: %s", strerror(errno));

    hiby_pcm_signal_ready = true;
}

static void *hiby_pcm_poll_thread_fn(void *arg)
{
    (void)arg;

    while (!hiby_pcm_poll_thread_stop)
    {
        if (handle && !hiby_pcm_dev_lost)
            pthread_kill(hiby_pcm_main_thread, SIGIO);
        usleep(hiby_pcm_poll_interval_us);
    }

    return NULL;
}

static void hiby_pcm_start_poll_thread(void)
{
    int err;

    hiby_pcm_mutex_init_once();
    hiby_pcm_signal_init_once();
    if (hiby_pcm_poll_thread_running)
        return;

    hiby_pcm_poll_thread_stop = false;
    err = pthread_create(&hiby_pcm_poll_thread, NULL, hiby_pcm_poll_thread_fn, NULL);
    if (err == 0)
        hiby_pcm_poll_thread_running = true;
    else
        panicf("Unable to start ALSA poll thread: %s", strerror(err));
}

#endif /* PCM_ALSA_HIBY_HOOKS_H */

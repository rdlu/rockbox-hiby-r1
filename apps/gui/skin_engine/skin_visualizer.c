/***************************************************************************
 *             __________               __   ___.
 *   Open      \______   \ ____   ____ |  | _\_ |__   _______  ___
 *   Source     |       _//  _ \_/ ___\|  |/ /| __ \ /  _ \  \/  /
 *   Jukebox    |    |   (  <_> )  \___|    < | \_\ (  <_> > <  <
 *   Firmware   |____|_  /\____/ \___  >__|_ \|___  /\____/__/\_ \
 *                     \/            \/     \/    \/            \/
 *
 * Copyright (C) 2026 Rodrigo Dlugokenski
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

/* The %vz skin tag: an audio visualizer drawn from the playing PCM data.
 *
 * The tag goes in the album art's viewport, after %Cd. What it draws
 * follows the settings "visualizer" (off, in front of the album art, behind
 * it, or in its place), "visualizer opacity" (of whichever is in front) and
 * "visualizer type". The picture uses the viewport's foreground
 * colour.
 */

#include "config.h"

#ifdef HAVE_SKIN_VISUALIZER

#include <string.h>
#include <stdlib.h>
#include "system.h"
#include "kernel.h"
#include "lcd.h"
#include "settings.h"
#include "pcm_mixer.h"
#include "fixedpoint.h"
#include "playback.h"
#include "buffering.h"
#include "wps_internals.h"
#include "skin_engine.h"
#include "skin_display.h"

#define FFT_BITS     10
#define FFT_N        (1 << FFT_BITS)
#define MAX_BARS     48
#define SCOPE_SPAN   512             /* samples across the oscilloscope */
#define VECTOR_DOTS  512

/* Spectrum scale: the band powers come out of bar_power_db() in units of
 * 1/256 dB above an arbitrary zero; a full-scale sine is about 78 dB. */
#define DB_TOP       (78 << 8)
#define DB_RANGE     (50 << 8)
#define DB_INPUT_SCALE 12330         /* 20*log10(256) */

#define LEVEL_MAX    4096            /* bar levels are 0..LEVEL_MAX */
#define FALL_TIME    (HZ * 5 / 10)   /* a full bar takes this long to fall */
#define CAP_HOLD     (HZ * 4 / 10)
#define CAP_FALL     (HZ * 12 / 10)
#define IDLE_AFTER   (HZ / 2)        /* silent this long: stop animating */

static struct
{
    /* newest sample last; mono for the spectrum and scope, stereo for the
     * vectorscope */
    int16_t mono[FFT_N];
    int16_t left[VECTOR_DOTS], right[VECTOR_DOTS];
    int fresh;                       /* contiguous new samples at the end */

    int32_t re[FFT_N], im[FFT_N];
    int16_t sine[FFT_N / 4 + 1];     /* Q15 quarter wave */
    int16_t window[FFT_N / 2];       /* Q15 Hann, first half */
    uint16_t rev[FFT_N];
    bool tables_ready;

    uint16_t band_edge[MAX_BARS + 1];
    int bands, band_rate;            /* what band_edge was built for */

    int level[MAX_BARS];
    int cap[MAX_BARS];
    long cap_tick[MAX_BARS];
    int scope_gain;                  /* Q8, slow automatic gain */

    long analysed_tick;              /* last analysis */
    long drawn_tick;                 /* last animated frame */
    long sound_tick;                 /* last time there was something to show */
    bool analysed, flat;
    int shown, shown_type;           /* the settings as last drawn */
    int scope_start;                 /* first sample of the scope trace */
} vis;

/* --- analysis ---------------------------------------------------------- */

static void init_tables(void)
{
    int i;
    for (i = 0; i <= FFT_N / 4; i++)
    {
        /* fp_sincos takes the phase as a fraction of 2^32, gives Q31 */
        long s = fp_sincos((unsigned long)i << (32 - FFT_BITS), NULL);
        vis.sine[i] = MIN(s >> 16, 32767);
    }
    for (i = 0; i < FFT_N / 2; i++)
    {
        long c;
        fp_sincos((unsigned long)i << (32 - FFT_BITS), &c);
        vis.window[i] = (32767 - MIN(c >> 16, 32767)) / 2;
    }
    for (i = 0; i < FFT_N; i++)
    {
        unsigned r = 0, b;
        for (b = 0; b < FFT_BITS; b++)
            if (i & (1 << b))
                r |= 1 << (FFT_BITS - 1 - b);
        vis.rev[i] = r;
    }
    vis.scope_gain = 256;
    vis.tables_ready = true;
}

static inline int sin_q15(int i)     /* i in 0..FFT_N/2 */
{
    return i <= FFT_N / 4 ? vis.sine[i] : vis.sine[FFT_N / 2 - i];
}

static inline int cos_q15(int i)     /* i in 0..FFT_N/2 */
{
    return i <= FFT_N / 4 ? vis.sine[FFT_N / 4 - i] : -vis.sine[i - FFT_N / 4];
}

/* In-place radix-2 FFT of vis.re/vis.im (already in bit-reversed order),
 * scaled down by FFT_N. The input carries 8 extra low bits so that the
 * scaling doesn't cost quiet passages their detail. */
static void fft(void)
{
    int32_t *re = vis.re, *im = vis.im;
    int len, i, j;

    for (len = 2; len <= FFT_N; len <<= 1)
    {
        int half = len / 2, step = FFT_N / len;
        for (i = 0; i < FFT_N; i += len)
        {
            for (j = 0; j < half; j++)
            {
                int wr = cos_q15(j * step), wi = -sin_q15(j * step);
                int32_t *ar = &re[i + j], *ai = &im[i + j];
                int32_t *br = &re[i + j + half], *bi = &im[i + j + half];
                int32_t tr = ((int64_t)*br * wr - (int64_t)*bi * wi) >> 15;
                int32_t ti = ((int64_t)*br * wi + (int64_t)*bi * wr) >> 15;
                int32_t ur = *ar, ui = *ai;
                *ar = (ur + tr) >> 1;
                *ai = (ui + ti) >> 1;
                *br = (ur - tr) >> 1;
                *bi = (ui - ti) >> 1;
            }
        }
    }
}

/* 10*log10(p) in 1/256 dB, from the position of the top bit and a linear
 * step between powers of two: good to about 0.3 dB */
static int power_db(uint64_t p)
{
    int n;
    unsigned frac;
    if (p == 0)
        return 0;
    n = 63 - __builtin_clzll(p);
    frac = n >= 8 ? (p >> (n - 8)) & 0xff : (p << (8 - n)) & 0xff;
    return (((n << 8) + frac) * 771) >> 8;      /* 3.0103 dB per bit */
}

/* Bar i covers FFT bins band_edge[i] .. band_edge[i+1]-1: spaced evenly in
 * pitch from 45 Hz to 16 kHz, but always at least one bin each */
static void set_bands(int bands, int rate)
{
    int i, prev = 0;
    if (bands == vis.bands && rate == vis.band_rate)
        return;
    for (i = 0; i <= bands; i++)
    {
        /* 45 Hz * 10^(51 dB * i / bands / 20); fp_factor takes Q16 dB */
        long f = (45 * fp_factor(((51L << 16) / bands) * i, 16)) >> 16;
        int bin = (int)(((int64_t)f * FFT_N + rate / 2) / rate);
        if (bin <= prev)
            bin = prev + 1;
        if (bin > FFT_N / 2)
            bin = FFT_N / 2;
        vis.band_edge[i] = prev = bin;
    }
    vis.bands = bands;
    vis.band_rate = rate;
}

/* Take the newest PCM into the sample history. Returns false when nothing
 * is playing. */
static bool capture(int *rate)
{
    int count = 0, dec, n, i, j;
    const int16_t *pcm = NULL;
    unsigned int sampr = mixer_get_frequency();

    if (mixer_channel_status(PCM_MIXER_CHAN_PLAYBACK) == CHANNEL_PLAYING)
        pcm = mixer_channel_get_buffer(PCM_MIXER_CHAN_PLAYBACK, &count);

    /* high sample rates are averaged down to 44.1 or 48 kHz */
    dec = MAX(1, (int)((sampr + 22050) / 44100));
    *rate = sampr / dec;

    n = pcm ? MIN(count / dec, FFT_N) : 0;
    vis.fresh = n;
    if (n == 0)
        return false;

    if (n < FFT_N)
        memmove(vis.mono, vis.mono + n, (FFT_N - n) * sizeof(int16_t));
    for (i = 0; i < n; i++)
    {
        int l = 0, r = 0;
        for (j = 0; j < dec; j++)
        {
            l += *pcm++;
            r += *pcm++;
        }
        l /= dec;
        r /= dec;
        vis.mono[FFT_N - n + i] = (l + r) / 2;
        if (i >= n - VECTOR_DOTS)
        {
            int k = VECTOR_DOTS - (n - i);
            vis.left[k] = l;
            vis.right[k] = r;
        }
    }
    if (n < VECTOR_DOTS)   /* not enough for a full set: repeat the newest */
    {
        for (i = 0; i < VECTOR_DOTS - n; i++)
        {
            vis.left[i] = vis.left[VECTOR_DOTS - n + i % n];
            vis.right[i] = vis.right[VECTOR_DOTS - n + i % n];
        }
    }
    return true;
}

/* Update the bar levels (and their peak caps) from the sample history */
static void analyse_spectrum(int bands, int rate, bool playing, long elapsed)
{
    int i, b;
    int fall = MAX(1, LEVEL_MAX * (int)elapsed / FALL_TIME);
    int cap_fall = MAX(1, LEVEL_MAX * (int)elapsed / CAP_FALL);

    set_bands(bands, rate);
    if (playing)
    {
        for (i = 0; i < FFT_N / 2; i++)
        {
            int j = FFT_N - 1 - i;
            vis.re[vis.rev[i]] = (vis.mono[i] * vis.window[i]) >> 7;
            vis.re[vis.rev[j]] = (vis.mono[j] * vis.window[i]) >> 7;
        }
        memset(vis.im, 0, sizeof(vis.im));
        fft();
    }

    for (b = 0; b < bands; b++)
    {
        int target = 0;
        if (playing)
        {
            uint64_t power = 0;
            int db;
            for (i = vis.band_edge[b]; i < vis.band_edge[b + 1]; i++)
                power += (int64_t)vis.re[i] * vis.re[i] +
                         (int64_t)vis.im[i] * vis.im[i];
            /* less the 8 extra bits the samples went in with */
            db = power_db(power) - DB_INPUT_SCALE - (DB_TOP - DB_RANGE);
            target = db * LEVEL_MAX / DB_RANGE;
            target = MAX(0, MIN(LEVEL_MAX, target));
        }
        vis.level[b] = MAX(target, vis.level[b] - fall);
        if (vis.level[b] >= vis.cap[b])
        {
            vis.cap[b] = vis.level[b];
            vis.cap_tick[b] = current_tick;
        }
        else if (TIME_AFTER(current_tick, vis.cap_tick[b] + CAP_HOLD))
            vis.cap[b] = MAX(vis.level[b], vis.cap[b] - cap_fall);
    }
}

/* --- drawing ----------------------------------------------------------- */

struct area
{
    struct screen *d;
    int x, y, w, h;
    unsigned fg, bg;
    bool edge;                       /* this pass draws the edges only */
    bool blend;                      /* mix the blocks with what is there */
};

/* Mixing two pictures needs to get at the pixels */
#if defined(HAVE_ALBUMART) && LCD_DEPTH == 16 && \
    LCD_PIXELFORMAT == RGB565 && LCD_STRIDEFORMAT == HORIZONTAL_STRIDE
#define VIS_CAN_BLEND

/* How much of each pixel the layer in front covers, in 32nds, from the
 * "visualizer opacity" setting. The layer behind is always solid. */
static int front_alpha;

/* front over back. The three fields of an RGB565 pixel are spread out over
 * 32 bits so that one multiplication scales them all. */
static inline fb_data mix(fb_data back, fb_data front)
{
    uint32_t b = (back | ((uint32_t)back << 16)) & 0x07e0f81f;
    uint32_t f = (front | ((uint32_t)front << 16)) & 0x07e0f81f;
    b = (b + (((f - b) * front_alpha) >> 5)) & 0x07e0f81f;
    return b | (b >> 16);
}

/* Clip a rectangle of the current viewport to the area and the viewport */
static bool clip(const struct area *a, int *x, int *y, int *w, int *h)
{
    struct viewport *vp = lcd_current_viewport;
    int x0 = MAX(MAX(a->x, 0), *x), y0 = MAX(MAX(a->y, 0), *y);
    int x1 = MIN(MIN(a->x + a->w, vp->width), *x + *w);
    int y1 = MIN(MIN(a->y + a->h, vp->height), *y + *h);
    *x = x0;
    *y = y0;
    *w = x1 - x0;
    *h = y1 - y0;
    return *w > 0 && *h > 0;
}

/* Mix a colour into a rectangle */
static void blend_rect(const struct area *a, int x, int y, int w, int h)
{
    struct viewport *vp = lcd_current_viewport;
    fb_data colour = a->fg;
    int row, i;
    if (!clip(a, &x, &y, &w, &h))
        return;
    for (row = 0; row < h; row++)
    {
        fb_data *p = FBADDR(vp->x + x, vp->y + y + row);
        for (i = 0; i < w; i++)
            p[i] = mix(p[i], colour);
    }
}

/* Mix the album art into what is drawn in the area */
static void blend_art(struct gui_wps *gwps, const struct area *a, int handle)
{
    struct viewport *vp = lcd_current_viewport;
    struct bitmap *bmp;
    short ax, ay, aw, ah;
    int x, y, w, h, row, i;
    if (!album_art_rect(gwps, handle, &bmp, &ax, &ay, &aw, &ah))
        return;
    x = ax; y = ay; w = aw; h = ah;
    if (!clip(a, &x, &y, &w, &h))
        return;
    for (row = 0; row < h; row++)
    {
        const fb_data *src = (const fb_data *)bmp->data +
                             (y - ay + row) * bmp->width + (x - ax);
        fb_data *p = FBADDR(vp->x + x, vp->y + y + row);
        for (i = 0; i < w; i++)
            p[i] = mix(p[i], src[i]);
    }
}
#endif /* VIS_CAN_BLEND */

/* A filled block. Over album art the picture is drawn twice: first every
 * block a pixel larger in the background colour (a->edge), then the blocks
 * themselves, so they stay visible on any picture. */
static void block(const struct area *a, int x, int y, int w, int h)
{
    if (w <= 0 || h <= 0)
        return;
#ifdef VIS_CAN_BLEND
    if (a->blend)
    {
        blend_rect(a, x, y, w, h);
        return;
    }
#endif
    if (a->edge)
    {
        int x0 = MAX(a->x, x - 1), y0 = MAX(a->y, y - 1);
        int x1 = MIN(a->x + a->w, x + w + 1), y1 = MIN(a->y + a->h, y + h + 1);
        a->d->fillrect(x0, y0, x1 - x0, y1 - y0);
    }
    else
        a->d->fillrect(x, y, w, h);
}

static void bar_layout(const struct area *a, int *bands, int *pitch, int *width,
                       int *x0)
{
    int n = MAX(8, MIN(MAX_BARS, a->w / 14));
    int p = MAX(2, a->w / n);
    int gap = MAX(1, p / 4);
    *bands = n;
    *pitch = p;
    *width = p - gap;
    *x0 = a->x + (a->w - (n * p - gap)) / 2;
}

static void draw_bars(const struct area *a, int type)
{
    int bands, pitch, bw, x0, b;
    bar_layout(a, &bands, &pitch, &bw, &x0);

    for (b = 0; b < bands; b++)
    {
        int x = x0 + b * pitch;
        if (type == VISUALIZER_MIRROR)
        {
            /* from the middle line, up and down */
            int half = MAX(1, vis.level[b] * (a->h / 2) / LEVEL_MAX);
            block(a, x, a->y + a->h / 2 - half, bw, 2 * half);
        }
        else if (type == VISUALIZER_BLOCKS)
        {
            /* stacked segments, like an LED meter */
            int seg = MAX(3, bw / 2), step = seg + MAX(1, seg / 3);
            int rows = a->h / step;
            int lit = (vis.level[b] * rows + LEVEL_MAX / 2) / LEVEL_MAX;
            int cap = (vis.cap[b] * rows + LEVEL_MAX / 2) / LEVEL_MAX;
            int r;
            for (r = 0; r < MAX(1, lit); r++)
                block(a, x, a->y + a->h - (r + 1) * step + (step - seg), bw, seg);
            if (cap > lit && cap > 1)
                block(a, x, a->y + a->h - cap * step + (step - seg), bw, seg);
        }
        else
        {
            int cap_h = MAX(2, bw / 4);
            int h = MAX(1, vis.level[b] * (a->h - cap_h - 1) / LEVEL_MAX);
            int cap = vis.cap[b] * (a->h - cap_h - 1) / LEVEL_MAX;
            block(a, x, a->y + a->h - h, bw, h);
            if (cap > h)
                block(a, x, a->y + a->h - cap - cap_h, bw, cap_h);
        }
    }
}

/* Gain (Q8) that brings the loudest of the samples to full scale, followed
 * slowly so the picture doesn't pump */
static int auto_gain(int peak)
{
    int want = 256 * 30000 / MAX(peak, 30000 / 16);   /* at most 16x */
    if (want < vis.scope_gain)
        vis.scope_gain = want;
    else
        vis.scope_gain += MAX(1, (want - vis.scope_gain) / 32);
    return vis.scope_gain;
}

/* Once per frame: where the scope trace starts, and the gain for it or
 * for the vectorscope */
static int scope_gain(int type, bool playing)
{
    int start = FFT_N - SCOPE_SPAN, peak = 0, i;

    if (!playing)
        return vis.scope_gain;
    if (type == VISUALIZER_VECTOR)
    {
        for (i = 0; i < VECTOR_DOTS; i++)
            peak = MAX(peak, (abs(vis.left[i]) + abs(vis.right[i])) / 2);
        return auto_gain(peak);
    }
    /* start at a rising zero crossing so a steady tone stands still */
    if (vis.fresh > SCOPE_SPAN + 1)
    {
        for (i = FFT_N - vis.fresh + 1; i < FFT_N - SCOPE_SPAN; i++)
        {
            if (vis.mono[i - 1] < 0 && vis.mono[i] >= 0)
            {
                start = i;
                break;
            }
        }
    }
    vis.scope_start = start;
    for (i = start; i < start + SCOPE_SPAN; i++)
        peak = MAX(peak, abs(vis.mono[i]));
    return auto_gain(peak);
}

static void draw_scope(const struct area *a, bool playing, int gain)
{
    const int thick = a->h >= 200 ? 3 : 2;
    int start = vis.scope_start, x, prev = 0;
    int mid = a->y + a->h / 2, amp = a->h / 2 - thick;

    if (!playing)
    {
        block(a, a->x, mid - thick / 2, a->w, thick);
        return;
    }

    for (x = 0; x < a->w; x += thick)
    {
        int s = vis.mono[start + x * (SCOPE_SPAN - 1) / a->w];
        int y = (s * gain) >> 8;
        y = mid - MAX(-32767, MIN(32767, y)) * amp / 32768;
        if (x == 0)
            prev = y;
        /* join to the previous column */
        block(a, a->x + x, MIN(y, prev) - thick / 2, MIN(thick, a->w - x),
              abs(y - prev) + thick);
        prev = y;
    }
}

/* Left against right, turned 45 degrees: mono is a vertical line, wide
 * stereo spreads sideways */
static void draw_vector(const struct area *a, bool playing, int gain)
{
    const int dot = a->h >= 200 ? 3 : 2;
    int cx = a->x + a->w / 2, cy = a->y + a->h / 2;
    int r = MIN(a->w, a->h) / 2 - dot, i;

    if (!playing)
    {
        block(a, cx - dot / 2, cy - dot / 2, dot, dot);
        return;
    }
    for (i = 0; i < VECTOR_DOTS; i++)
    {
        int side = ((vis.left[i] - vis.right[i]) / 2 * gain) >> 8;
        int midv = ((vis.left[i] + vis.right[i]) / 2 * gain) >> 8;
        int x = cx + MAX(-32767, MIN(32767, side)) * r / 32768;
        int y = cy - MAX(-32767, MIN(32767, midv)) * r / 32768;
        block(a, x - dot / 2, y - dot / 2, dot, dot);
    }
}

#ifdef HAVE_ALBUMART
/* The art the skin would be showing, or -1 */
static int art_handle(struct gui_wps *gwps)
{
    struct wps_data *data = gwps->data;
    if (!SKINOFFSETTOPTR(get_skin_buffer(data), data->albumart))
        return -1;
    return playback_current_aa_hid(data->playback_aa_slot);
}
#endif

/* Paint what is behind the visualizer: the album art, or nothing */
static void draw_background(struct gui_wps *gwps, const struct area *a,
                            bool with_art)
{
    struct screen *d = gwps->display;
    d->set_drawmode(DRMODE_SOLID);
    d->set_foreground(a->bg);
    d->fillrect(a->x, a->y, a->w, a->h);
    d->set_foreground(a->fg);
#ifdef HAVE_ALBUMART
    if (with_art)
        draw_album_art(gwps, art_handle(gwps), false);
#else
    (void)with_art;
#endif
}

/* Ticks between frames while the visualizer is on screen and moving, or 0
 * when it isn't and the peak meters' rate will do */
int skin_visualizer_interval(void)
{
    static const unsigned char fps[] = { 10, 15, 20, 25 };
    if (global_settings.visualizer == VISUALIZER_OFF || vis.flat ||
        !TIME_BEFORE(current_tick, vis.drawn_tick + HZ / 2))
        return 0;
    return (HZ + fps[global_settings.visualizer_fps & 3] / 2) /
           fps[global_settings.visualizer_fps & 3];
}

void draw_visualizer(struct gui_wps *gwps, struct skin_viewport *skin_vp,
                     struct skin_visualizer *sv, bool full_refresh)
{
    struct wps_data *data = gwps->data;
    int show = global_settings.visualizer;
    int type = global_settings.visualizer_type;
    struct area a = {
        .d = gwps->display,
        .x = sv->x, .y = sv->y, .w = sv->width, .h = sv->height,
        .fg = skin_vp->vp.fg_pattern, .bg = skin_vp->vp.bg_pattern,
        .edge = false, .blend = false,
    };
    bool playing, with_art = false, art_in_front = false, art_only = false;
    int rate, bands, pitch, bw, x0, b, pass, gain = 256;
    long elapsed;

    if (gwps->display->screen_type != SCREEN_MAIN || a.w < 16 || a.h < 16)
        return;

    if (show == VISUALIZER_OFF)
    {
        /* Leave the box to %Cd. When the visualizer has just been turned
         * off, put the art back first. */
        if (vis.shown != VISUALIZER_OFF && !full_refresh)
            draw_background(gwps, &a, true);
        vis.shown = VISUALIZER_OFF;
        return;
    }

    data->peak_meter_enabled = true;     /* asks for the fast refresh */
#ifdef HAVE_LCD_SLEEP
    if (!lcd_active())
        return;
#endif
    if (!vis.tables_ready)
        init_tables();

#ifdef HAVE_ALBUMART
    {
        struct skin_albumart *aa =
            SKINOFFSETTOPTR(get_skin_buffer(data), data->albumart);
        if (aa)
            aa->draw_handle = -1;        /* drawn here, below */
        if (show != VISUALIZER_ONLY && art_handle(gwps) >= 0)
        {
#ifdef VIS_CAN_BLEND
            /* 30, 50, 70, 85 and 100% */
            static const unsigned char alpha[] = { 10, 16, 22, 27, 32 };
            front_alpha = alpha[MIN(global_settings.visualizer_opacity, 4)];
            a.blend = show == VISUALIZER_OVER_ART && front_alpha < 32;
            art_in_front = show == VISUALIZER_BEHIND_ART && front_alpha < 32;
            /* solid art in front hides the visualizer altogether */
            art_only = show == VISUALIZER_BEHIND_ART && front_alpha == 32;
#else
            art_only = show == VISUALIZER_BEHIND_ART;
#endif
            with_art = !art_in_front;
        }
    }
#endif

    /* several tags, or a refresh within the same tick, share one analysis */
    elapsed = current_tick - vis.analysed_tick;
    if (!vis.analysed || elapsed > 0)
    {
        if (!vis.analysed || elapsed > HZ / 4)
            elapsed = HZ / 4;
        playing = capture(&rate);
        bar_layout(&a, &bands, &pitch, &bw, &x0);
        analyse_spectrum(bands, rate, playing, elapsed);
        vis.analysed_tick = current_tick;
        vis.analysed = true;
        if (playing)
            vis.sound_tick = current_tick;
    }
    else
        playing = vis.fresh > 0;

    /* Nothing to animate once playback has stopped and the bars are down:
     * draw that once and let the screen rest */
    if (!playing && TIME_AFTER(current_tick, vis.sound_tick + IDLE_AFTER))
    {
        bool down = true;
        for (b = 0; b < MAX_BARS; b++)
            if (vis.level[b] > 0 || vis.cap[b] > 0)
                down = false;
        if (down && vis.flat && vis.shown == show &&
            vis.shown_type == type && !full_refresh)
            return;
        vis.flat = down;
    }
    else
        vis.flat = false;

    draw_background(gwps, &a, with_art);
    if (type == VISUALIZER_SCOPE || type == VISUALIZER_VECTOR)
        gain = scope_gain(type, playing);
    /* the edging pass is for solid blocks on a picture only */
    for (pass = with_art && !a.blend ? 0 : 1; pass < 2 && !art_only; pass++)
    {
        a.edge = pass == 0;
        gwps->display->set_foreground(a.edge ? a.bg : a.fg);
        switch (type)
        {
            case VISUALIZER_SCOPE:
                draw_scope(&a, playing, gain);
                break;
            case VISUALIZER_VECTOR:
                draw_vector(&a, playing, gain);
                break;
            default:
                draw_bars(&a, type);
                break;
        }
    }
#ifdef VIS_CAN_BLEND
    if (art_in_front)
        blend_art(gwps, &a, art_handle(gwps));
#endif
    vis.shown = show;
    vis.shown_type = type;
    vis.drawn_tick = current_tick;
}

#endif /* HAVE_SKIN_VISUALIZER */

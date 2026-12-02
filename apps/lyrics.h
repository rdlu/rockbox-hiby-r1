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
#ifndef _LYRICS_H_
#define _LYRICS_H_

#include <stdbool.h>
#include "metadata.h"

/* The lyrics viewer plugin */
#define LYRICS_PLUGIN PLUGIN_APPS_DIR "/lrcplayer.rock"

/* True if the lyrics viewer would find lyrics for this track: embedded in
   its tags, or in a .lrc, .lrc8, .snc or .txt file named after it, looked
   up the way the viewer does with its default settings. The answer for the
   last track asked about is kept, so asking on every redraw is cheap. */
bool lyrics_available(const struct mp3entry *id3);

/* Show the lyrics of the playing track. Returns true if USB was plugged in. */
bool lyrics_show(void);

#endif /* _LYRICS_H_ */

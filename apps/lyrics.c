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
#include <stdio.h>
#include <string.h>
#include "config.h"
#include "system.h"
#include "file.h"
#include "dir.h"
#include "misc.h"
#include "audio.h"
#include "plugin.h"
#include "lyrics.h"

/* What lrcplayer looks for, in its order, with its default "/Lyrics"
   directory (its setting lives in the plugin's own config). */
static const char * const lyrics_exts[] = { ".lrc", ".lrc8", ".snc", ".txt" };
#define LYRICS_DIR "/Lyrics"

/* Look for <name><ext> in each directory of the track's path, from its own
   up to the root, and in a LYRICS_DIR folder inside each; base is prefixed
   to every directory, as lrcplayer does for a top-level lyrics folder. */
static bool lyrics_file_in(const char *base, const char *trackpath,
                           const char * const names[])
{
    char dir[MAX_PATH], file[MAX_PATH];
    char *slash;

    strmemccpy(dir, trackpath, sizeof dir);
    while ((slash = strrchr(dir, '/')) != NULL)
    {
        *slash = '\0';
        for (int sub = 0; sub < 2; sub++)
        {
            int len = snprintf(file, sizeof file, "%s%s%s/", base, dir,
                               sub ? LYRICS_DIR : "");
            if (len >= (int)sizeof file || !dir_exists(file))
                continue;
            for (unsigned e = 0; e < ARRAYLEN(lyrics_exts); e++)
                for (int n = 0; names[n]; n++)
                {
                    snprintf(file + len, sizeof file - len, "%s%s",
                             names[n], lyrics_exts[e]);
                    if (file_exists(file))
                        return true;
                }
        }
    }
    return false;
}

static bool lyrics_file_exists(const struct mp3entry *id3)
{
    char name[MAX_PATH], title[MAX_PATH];
    const char *names[3] = { name, NULL, NULL };
    const char *base = strrchr(id3->path, '/');
    char *dot;

    if (!base)
        return false;
    strmemccpy(name, base + 1, sizeof name);
    if ((dot = strrchr(name, '.')) != NULL)
        *dot = '\0';
    /* lrcplayer also tries the title, made safe for a file name */
    if (id3->title && strcmp(name, id3->title))
    {
        strmemccpy(title, id3->title, sizeof title);
        fix_path_part(title, 0, sizeof title - 1);
        names[1] = title;
    }

    return lyrics_file_in("", id3->path, names)
        || (dir_exists(LYRICS_DIR)
            && lyrics_file_in(LYRICS_DIR, id3->path, names));
}

static char last_path[MAX_PATH];
static bool last_found;

bool lyrics_available(const struct mp3entry *id3)
{
    if (!id3 || !id3->path[0])
        return false;
    if (id3->has_embedded_lyrics)
        return true;
    if (strcmp(last_path, id3->path))
    {
        strmemccpy(last_path, id3->path, sizeof last_path);
        last_found = lyrics_file_exists(id3);
    }
    return last_found;
}

bool lyrics_show(void)
{
    int ret = plugin_load(LYRICS_PLUGIN, NULL);
    last_path[0] = '\0'; /* the viewer may have saved a new .lrc file */
    return ret == PLUGIN_USB_CONNECTED;
}

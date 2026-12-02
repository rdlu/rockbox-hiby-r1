# Rockbox for the HiBy R1, with Bluetooth

This is a fork of [Rockbox](https://www.rockbox.org) for the **HiBy R1**.
It adds Bluetooth headphone support and a set of R1 fixes on top of
upstream Rockbox's hosted HiBy port.

It is unofficial and experimental. Please don't report problems with
this build to the Rockbox project; open an
[issue here](../../issues) instead.

## What it adds

**Bluetooth audio**
- A **Bluetooth** entry in the main menu, where you can scan for, pair,
  connect and disconnect headphones. It also shows the codec in use.
- Playback goes through the stock firmware's BlueALSA (A2DP). The codec
  is negotiated by HiBy's Bluetooth stack.
- Rockbox's volume control drives the headphones' volume (AVRCP absolute
  volume).
- If the headphones turn off or go out of range, playback pauses like a
  headphone unplug and falls back to the local output. When they come
  back, audio is routed to them again.
- The last connected headphones are reconnected at boot. Disconnecting
  from the menu forgets them.

**USB**

These build on the USB-DAC and USB mode settings from upstream's HiBy
port (Settings → General Settings → System → USB).
- With **USB mode** set to mass storage and **USB-DAC** set to "Always"
  or "While In USB Mass-Storage Mode", the computer gets the SD card and
  a USB sound card at the same time. Before, turning on the DAC removed
  the card.
- While the DAC is in use, the USB screen shows "USB-DAC Active" with
  the current volume, and the volume keys change it.
- The player unmounts the SD card while the computer has it, and mounts
  it again when you unplug. Files the computer writes show up straight
  away, and the card no longer comes up as "not properly unmounted".
  This also works if you plug in while a track is playing.

**R1 fixes**
- The power button powers off reliably, including while charging, so
  the SD card isn't left corrupted.
- The bootloader no longer fails with "Cannot boot Rockbox!" on V2.0
  firmware when it races the stock firmware mounting the SD card.
- Fixes for crashes and freezes caused by HiBy's Bluetooth libraries
  running on threads Rockbox doesn't own.

**General**
- The database can show per-track tags such as year in album and artist
  lists, e.g. `%04d - %s` year/album formats in tagnavi.
- Smartphone-style key lock: while locked, the backlight timeout is
  short, and with the screen off the first press only wakes it.

**Visualizer**
- Themes can show a visualizer where the album art is, with the new
  `%vz` skin tag. The stock themes don't use it yet.
- **Visualizer** (Settings → Theme Settings) chooses between the album
  art alone, the visualizer in front of it, the visualizer behind it,
  and the visualizer in the art's place. **Front Layer Opacity** makes
  whichever is in front see-through: 30, 50, 70, 85 or 100%. What is
  behind stays solid. **Visualizer Type** picks spectrum bars, spectrum blocks, a
  mirrored spectrum, an oscilloscope or a stereo vectorscope.
- Up in the quick screen opens these four settings. Leaving them goes
  straight back to the play screen.
- **Visualizer Frame Rate** sets how often it is redrawn: 10, 15 (the
  default), 20 or 25 times a second. More is smoother and uses more
  battery with the screen on.

**Lyrics**
- Down in the quick screen opens the lyrics of the playing track; it
  also says whether the track has any. Left and right are still shuffle
  and repeat.
- To go back to the play screen, tap the top-right cell (3×3 grid touch
  mode), tap anywhere (point mode), or hold Play.
- Lyrics come from a `.lrc`, `.lrc8`, `.snc` or `.txt` file named after
  the track (next to it, in a `Lyrics` folder beside it, or under
  `/Lyrics`), from an MP3's ID3 SYLT/USLT frame, or from a FLAC file's
  `LYRICS` or `UNSYNCEDLYRICS` tag. Timed lyrics (`[mm:ss.xx]` lines)
  scroll with the song.
- The new `%ly` skin tag is true when the track has lyrics, for a badge
  such as `%?ly<LRC|>`. The stock themes don't use it yet.
- The top and bottom slots only hold these shortcuts while they are
  empty (or hold a visualizer setting). Putting another setting there,
  from its context menu, replaces the shortcut.

## Status

| | |
|---|---|
| Stock firmware tested | V2.0 (Broadcom Bluetooth hardware) |
| Stock firmware V1.6 | untested |
| Newer R1 units with AIC8800 Bluetooth | untested |

## Installing

Each [release](../../releases) contains:

- `rockbox.zip`: the `.rockbox` folder for the SD card
- `bootloader.r1`: the bootloader that starts Rockbox from the stock firmware
- `SHA256SUMS`

Releases don't include a patched HiBy firmware, because that would mean
redistributing HiBy's software. You patch your own copy:

1. Unzip `rockbox.zip` to the root of the SD card. If you already have
   Rockbox installed, copying over it keeps your settings and themes.
2. Get the stock `r1.upt` for your firmware version, e.g. from HiBy's
   site, or from the SD card root after an on-device update.
3. Patch it with the bootloader. On Linux or macOS, with `7z`,
   `squashfs-tools` and `genisoimage` (`cdrtools` on macOS) installed:
   ```sh
   tools/r1_patcher/r1_patcher.sh r1.upt bootloader.r1   # writes r1_rb.upt
   ```
4. Rename the result to `r1.upt`, put it in the SD card root, and run the
   firmware update from the player's settings.

To go back to stock, flash the unpatched `r1.upt` the same way.

## Building

You need Linux (or macOS for the firmware patch step),
[mise](https://mise.jdx.dev), and the usual toolchain build dependencies:
gcc/g++, make, texinfo, automake, autoconf, libtool, flex, bison and perl.

```sh
mise run toolchain        # once: builds the mipsel cross toolchain (~30 min)
mise run zip              # build-r1/rockbox.zip
mise run bootloader       # build-r1-boot/bootloader.r1
UPT=~/r1.upt mise run firmware   # patched update file in dist/
```

`mise tasks` lists everything else, including deploying straight to a
mounted SD card and building voice files. Machine-specific settings
(`SDCARD`, `VOICE_LANGS`, `RB_TOOLCHAIN`) go in the environment or a
`mise.local.toml` (gitignored). See the top of `mise.toml`.

Without mise, follow `docs/README`, using `--target=hibyr1` (and
`--type=B` for the bootloader).

## Reporting problems

Open an issue with:

- the release or commit you're running
- the stock firmware version (V1.6 or V2.0)
- your headphone model, for Bluetooth problems
- what you did, what happened, and what you expected

## Credits

- **[Rockbox](https://www.rockbox.org)** and its contributors, for the
  firmware and the hosted HiBy port this builds on. See `docs/CREDITS`.
- **Krish Paul** ([@bidhata](https://github.com/bidhata)) wrote the
  original Bluetooth support in
  [hiby-r1-rockbox-bt](https://github.com/bidhata/hiby-r1-rockbox-bt):
  the Bluetooth controller and menu, the BlueALSA PCM backend and the
  absolute volume support. This fork imports that work and builds on it.
- **Rodrigo Dlugokenski**: route monitoring and reconnecting, Bluetooth
  stability fixes, and the R1 fixes listed above.

## License

Rockbox is licensed under the GNU General Public License, version 2 or
later. See `docs/COPYING`. The Bluetooth sources from
hiby-r1-rockbox-bt are MIT-licensed upstream and carry the Rockbox
GPLv2+ header; they're distributed here under GPLv2+ with the rest of
the code.

<p align="center"><img src="art/splash.svg" width="420" alt="PiPSX"></p>

<h3 align="center">A bare-metal PlayStation for the Raspberry Pi 4 / 400</h3>
<p align="center"><i>All four processor cores, no Linux underneath</i></p>

<p align="center">
<img src="https://img.shields.io/badge/version-v0.02-2b6cb0" alt="v0.02">
<img src="https://img.shields.io/badge/Raspberry%20Pi-4%20%2F%20400-c51a4a" alt="Raspberry Pi 4 / 400">
<a href="LICENSE"><img src="https://img.shields.io/badge/license-GPL%203-3c873a" alt="GPL 3"></a>
</p>

The Pi starts straight into the list of games, without an operating system underneath. The console itself comes
from [PCSX-ReARMed](https://github.com/libretro/pcsx_rearmed), the access to the Pi's hardware from
[Circle](https://github.com/rsta2/circle).

> First version (v0.02). For trying out: so far tested in an emulator only, not yet on a real Pi.

<p align="center"><img src="docs/screens/menu.png" width="48%" alt="The menu"> <img src="docs/screens/game.png" width="48%" alt="The menu during a game"></p>

## Quick start

1. Write the image `PiPSX-v0.02.img` to an SD card, for example with the Raspberry Pi Imager
2. Copy your games to the folder `games` of the drive **PIPSX** (600 MB)
3. Put the card into the Pi 4 / 400, connect a monitor to HDMI 0 and a controller, switch on

Games and BIOS are **not included**. Use the discs and the console you own.
Formats: `.cue` + `.bin`, `.chd`, `.pbp`, `.iso`, `.img`, `.ccd`, `.mds`, `.m3u` for several discs, `.exe`.

A BIOS is optional: without one the built-in replacement of PCSX-ReARMed is used, and many games run with it. For
the best compatibility put the BIOS of your console (512 KB, for example `scph5502.bin`) into the folder `bios`.
With several files the one that fits the region of the game is taken.

## The menu

The **PS / Home button**, **Select + Start** held for a moment, or Esc / F12 on a keyboard. Everything can be done with the controller:
cross chooses, circle goes back, L1 / R1 change the area. The menu is in English or German (System, *Language*).

- saved states with a picture, ten for each game; a memory card for each game or one for all
- double resolution, the dithering of the console on or off, the monitor follows 50 / 60 Hz
- controllers over USB and Bluetooth (DualShock 4, Switch Pro and others), joysticks at the GPIO;
  a controller nobody knows asks for its buttons once
- sound over HDMI, USB or the jack
- WLAN: the card as a network drive and in the browser

Keyboard as player 1: arrows, X C S D = cross circle square triangle, Q R = L1 R1, W E = L2 R2, Enter = Start, Space = Select.
*Print* makes a screenshot.

## Four cores

| Core | Work |
|---|---|
| 0 | USB, picture on the monitor, mixing of the sound, menu, network |
| 1 | the processor of the PlayStation (recompiler for ARM64) |
| 2 | its graphics |
| 3 | its sound, reading the disc ahead, compiling |

*Picture, Show speed* shows how busy they are.

## Building

On Linux (x86-64) with `git curl make python3 mtools parted gcc`:

```
scripts/setup.sh          # toolchain, Circle, PCSX-ReARMed, firmware
scripts/build-kernel.sh
scripts/make-image.sh     # work/out/PiPSX-v0.02.img
```

`DATA_MB=0 scripts/make-image.sh` makes a small image; the Pi then sets up the drive PIPSX over the whole card at the first start.

## Licences and thanks

PiPSX is under the [GPL 3](LICENSE). It contains or builds on
[PCSX-ReARMed](https://github.com/libretro/pcsx_rearmed) (GPL 2 or later) by notaz and many others, with the NEON
renderer by Exophase and the dynamic recompiler by Ari64; [Circle](https://github.com/rsta2/circle) (GPL 3) by
Rene Stange; [FatFs](http://elm-chan.org/fsw/ff/) by ChaN; the font [Inter](https://rsms.me/inter/) (OFL).
The firmware of the Raspberry Pi and of its Bluetooth and WLAN chip have licences of their own, in the image.

PiPSX has nothing to do with Sony. "PlayStation" is a trademark of Sony Interactive Entertainment.

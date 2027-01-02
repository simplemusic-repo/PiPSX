<p align="center"><img src="art/splash.svg" width="420" alt="PiPSX"></p>

<h3 align="center">A bare-metal PlayStation for the Raspberry Pi 3, Zero 2 W, 4 and 400</h3>
<p align="center"><i>All four processor cores, no Linux underneath</i></p>

<p align="center">
<img src="https://img.shields.io/badge/version-v0.15-2b6cb0" alt="Version">
<img src="https://img.shields.io/badge/Raspberry%20Pi-3%20%2F%20Zero%202%20W%20%2F%204%20%2F%20400-c51a4a" alt="Raspberry Pi 3 / Zero 2 W / 4 / 400">
<a href="LICENSE"><img src="https://img.shields.io/badge/license-GPL%203-3c873a" alt="GPL 3"></a>
</p>

The Pi starts straight into the list of games, without an operating system underneath. The console itself comes
from [PCSX-ReARMed](https://github.com/libretro/pcsx_rearmed), the access to the Pi's hardware from
[Circle](https://github.com/rsta2/circle).

> Early stage of development (v0.15). For trying out: runs on a Pi 400, but only few games
> have been tried so far. It starts on a Pi 3 as well; the Zero 2 W has not been tried yet.

<p align="center"><img src="docs/screens/menu.png" width="32%" alt="The games"> <img src="docs/screens/picture.png" width="32%" alt="The settings of the picture"> <img src="docs/screens/game.png" width="32%" alt="The menu during a game"></p>

## Quick start

1. Download `PiPSX v0.15.zip`, unpack it and write the image to an SD card, for example with the Raspberry Pi Imager.
   Everything on the card is erased
2. Put the card into the Pi, connect a monitor to HDMI 0 and a controller, switch on. **At the first start**
   PiPSX makes its data partition **PIPSX** over the whole rest of the card, with all folders. This takes a few seconds
3. Copy your games to the folder `games`: over the network (see below), or switch off and put the card into the computer

**To update** (from v0.15 on): switch WLAN on, then *System, Look for an update*. PiPSX asks GitHub, shows what is new and
installs it. It asks only then, never by itself. Games, saves and settings stay, and *Version before* goes back.
Without WLAN, copy `Update PiPSX v….zip`, as it is, to the drive PIPSX and choose the same.
From an older version, or by hand: unpack `Update PiPSX v0.15.zip` on a computer and copy what is in it to the drive PIPSXBOOT.

If the power goes off during an update, the Pi still starts, and that start finishes it.

Games and BIOS are **not included**. Use the discs and the console you own.
Formats: `.cue` + `.bin`, `.chd`, `.pbp`, `.iso`, `.img`, `.ccd`, `.mds`, `.m3u` for several discs, `.exe`.

A BIOS is optional: without one the built-in replacement of PCSX-ReARMed is used, and many games run with it. For
the best compatibility put the BIOS of your console (512 KB, for example `scph5502.bin`) into the folder `bios`.
With several files the one that fits the region of the game is taken.

### Which Pi?

| | Pi 4 / 400 | Pi 3B, 3B+, 3A+ | Zero 2 W |
|---|---|---|---|
| improved picture at first | *Medium* (2 x) | *Low* (1 x) | *Low* (1 x) |
| sound | HDMI, USB, jack (Pi 4) | HDMI, jack | HDMI |
| monitor follows 50 / 60 Hz | yes | no | no |
| game in memory | whole, from 2 GB on | whole or a large part (3A+: about 100 MB) | about 100 MB |

One card for all: the Pi takes its own kernel. The Pi 5 is not supported.

### Over the network

Menu > *Network*: switch WLAN on, choose your network, enter its password. The Pi then appears under "Network" in
the Windows Explorer and the Mac Finder:

- the drive `\\PIPSX\pipsx` (Mac: `smb://pipsx.local/pipsx`), any user name, password `pipsx` (can be changed in the menu)
- the file page in any browser, also on a phone: `http://pipsx.local` or the address from the menu

Shared are `games`, `bios`, `saves`, `states` and `scr`, for reading and writing, and the log. New games appear in the
list by themselves.

## The menu

The **PS / Home button**, **Select + Start** together, or Esc / F11 / F12 on a keyboard. Everything can be done with the controller:
cross chooses (a small arrow: it opens a list), circle or left goes back, L1 / R1 change the area. The menu is in English or German (System, *Language*).

- saved states with a picture, ten for each game; a memory card for each game or one for all
- an improved picture in the levels *Low*, *Medium* and *High*, each part also on its own (see below)
- the monitor follows 50 / 60 Hz (Pi 4 / 400); the picture sharp, soft or with the lines of a tube
- controllers of many makers over USB and Bluetooth, keyboard, mouse, joysticks at the GPIO ([see below](#controllers-keyboard-mouse))
- sound over HDMI, the jack or USB (Pi 4 / 400)
- WLAN: the folders of the card as a network drive and in the browser
- update from the menu
- the game is read into the memory of the Pi while you play: after that the SD card no longer interrupts it
- *Console, Processor of the console*: faster than the original, for games that were slow on the console itself

## Controllers, keyboard, mouse

What [Pi4000](https://github.com/simplemusic-repo/Pi4000) knows about controllers is in PiPSX too, with both sticks.

| Controller | USB | Bluetooth |
|---|---|---|
| PlayStation 4, and look-alikes | yes | yes |
| PlayStation 5 | yes | - |
| PlayStation 3 | yes | - |
| Switch Pro, and look-alikes | yes | yes |
| Xbox One, Series | yes | yes, also those with Bluetooth LE |
| Xbox 360 of any maker, wireless receiver for four, the first Xbox | yes | - |
| 8BitDo and others that describe their buttons | yes | yes |
| simple controllers, adapters for one or two PlayStation controllers | yes | - |

Most of them have been tried with made-up devices in an emulator only: **please tell which ones work**, and add
`log.txt` if one does not. A controller nobody knows asks for its buttons once; *Controllers, Assign buttons* does it again.

**Bluetooth:** *Controllers, find controllers*, and hold the controller's pairing button (PS4: Share + PS). It comes back by itself later.

**Keyboard:** arrows, X C S D = cross circle square triangle, Q R = L1 R1, W E = L2 R2, F G = L3 R3, Enter = Start,
Space = Select. *Controllers, Keyboard* makes it player 1 or 2; *set its keys* chooses others. *Print* makes a screenshot.

**Mouse:** works in the menu: left button chooses, right goes back, the wheel moves, the middle one opens the menu and leaves it.
For games that support the PlayStation mouse, plug it in with *Controllers, PlayStation mouse*, port 1 or 2.

## The improved picture

The console rounds every corner to whole points and stretches textures without regard to depth: that is why everything
trembles and bends. PiPSX keeps the corners as they were before the rounding and draws the picture a second time beside
the original:

- **steady picture**: exact corners, textures right in depth. Slanted walls are drawn as one surface, so that their
  texture does not creep while you walk; walls right in front of the camera, which many games leave out, are filled
- **smooth textures**, those of 3D objects or all
- **full colours** instead of 15 bits with a pattern
- **2, 3 or 4 times the resolution**

What is covered by something in front of it is not drawn at all; that saves a lot of work. If a game is still too much,
PiPSX lowers the resolution by itself. *Off* shows the picture of the console.

## Four cores

| Core | Work |
|---|---|
| 0 | USB, picture on the monitor, mixing of the sound, menu, network |
| 1 | the processor of the PlayStation (recompiler for ARM64); in its pauses it helps with the improved picture |
| 2 | its graphics, the improved picture |
| 3 | its sound, reading the game into memory, compiling, helps with the improved picture |

*Picture, Show speed* shows how busy they are.

## Building

On Linux (x86-64) with `git curl make python3 mtools parted gcc 7z`:

```
scripts/setup.sh          # toolchain, Circle, PCSX-ReARMed, firmware
scripts/build-kernel.sh
scripts/make-image.sh     # work/out: PiPSX v0.15.zip and Update PiPSX v0.15.zip
```

## Licences and thanks

PiPSX is under the [GPL 3](LICENSE). It contains or builds on
[PCSX-ReARMed](https://github.com/libretro/pcsx_rearmed) (GPL 2 or later) by notaz and many others, with the NEON
renderer by Exophase and the dynamic recompiler by Ari64; [Circle](https://github.com/rsta2/circle) (GPL 3) by
Rene Stange; [FatFs](http://elm-chan.org/fsw/ff/) by ChaN; the font [Inter](https://rsms.me/inter/) (OFL);
[Mbed TLS](https://github.com/Mbed-TLS/mbedtls) and [miniz](https://github.com/richgel999/miniz) for the update.
The controllers come from [Pi4000](https://github.com/simplemusic-repo/Pi4000); thanks to **hrwath**, **mcgurk** and **katrav2**
for what they found out there about Bluetooth, joysticks at the GPIO and DragonRise controllers.
The firmware of the Raspberry Pi and of its Bluetooth and WLAN chip have licences of their own, in the image.

PiPSX has nothing to do with Sony. "PlayStation" is a trademark of Sony Interactive Entertainment.

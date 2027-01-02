PiPSX - a PlayStation without an operating system, for the Raspberry Pi 3, Zero 2 W, 4
and 400

At the first start PiPSX makes the drive PIPSX over the whole rest of the card,
with these folders:

games    your games: .cue + .bin, .chd, .pbp, .iso, .img, .m3u (several discs), .exe
bios     the BIOS of your own console, for example scph5501.bin. Without one the
         built-in replacement is used; most games run with it, some do not.
saves    memory cards, one for each game, made by themselves
states   saved states
scr      screenshots (Print key)
sys      settings, log.txt, firmware for Bluetooth and WLAN

Over the network (menu > Network > WLAN): \\PIPSX\pipsx, any user name,
password pipsx, or http://pipsx.local in the browser.

To update: menu, System, Look for an update (WLAN on). By hand: copy what is in
"Update PiPSX v....zip" to the drive PIPSXBOOT.

Menu: PS/Home button, or hold Select + Start, or F12 on the keyboard.
Games and BIOS are not included.

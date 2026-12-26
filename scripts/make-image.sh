#!/usr/bin/env bash
# Build the SD card image: only a small FAT32 boot partition. The Pi makes the exFAT
# data partition PIPSX at the first start, over the whole rest of the card.
# Beside it "Update PiPSX vX.zip": only the two kernels, for a card that is in use already.
# For tests: TESTGAMES="file file" puts games on it, TESTINI=file the settings; then
# the image has a data partition (DATA_MB, 1 GB) already.
set -euo pipefail
. "$(dirname "$0")/env.sh"
NAME=${NAME:-PiPSX v$VERSION}
OUT=$WORK/out; IMG=$OUT/$NAME.img; FW=$WORK/firmware
K=("$WORK/build/rpi4/kernel8-rpi4.img" "$WORK/build/rpi3/kernel8.img")		# Pi 4, 400; Pi 3, 3+, Zero 2 W
for k in "${K[@]}"; do grep -qa "PiPSX v$VERSION" "$k" || { echo "$k is not v$VERSION: build it first" >&2; exit 1; }; done
mkdir -p "$OUT"; rm -f "$IMG" "$OUT/$NAME.zip"
BOOT_MB=41
if [[ -n ${TESTGAMES:-}${TESTINI:-} ]]; then DATA_MB=${DATA_MB:-1024}; else DATA_MB=${DATA_MB:-0}; fi
[[ $DATA_MB = 0 ]] || BOOT_MB=128		# mkdata.c takes the second partition
truncate -s $((BOOT_MB + DATA_MB))M "$IMG"
if [[ $DATA_MB != 0 ]]; then
	parted -s "$IMG" mklabel msdos mkpart primary fat32 1MiB ${BOOT_MB}MiB mkpart primary ntfs ${BOOT_MB}MiB 100% set 1 boot on 2>/dev/null
else
	parted -s "$IMG" mklabel msdos mkpart primary fat32 1MiB 100% set 1 boot on 2>/dev/null
fi
P="$IMG@@1M"
mformat -i "$P" -F -c 1 -T $(((BOOT_MB - 1) * 2048)) -h 255 -s 63 -H 2048 -v PIPSXBOOT ::
mcopy -i "$P" "$FW"/{start4.elf,fixup4.dat,LICENCE.broadcom,COPYING.linux} "$FW"/bcm2711*.dtb \
	"$FW"/{bootcode.bin,start.elf,fixup.dat} "$FW"/bcm2710*.dtb ::
mcopy -i "$P" "$PX_ROOT"/image/{config.txt,hdmi.txt,cmdline.txt} "$PX_ROOT/LICENSE" ::
mcopy -i "$P" "${K[@]}" ::
D=$(mktemp -d)/data; trap 'rm -rf "${D%/data}"' EXIT
mkdir -p "$D"/{games,bios,saves,states,scr,sys/bt,sys/wlan}
sed 's/$/\r/' "$PX_ROOT/image/README.txt" > "$D/README.txt"		# line ends for Windows
mcopy -i "$P" "$D/README.txt" ::
cp "$PX_ROOT"/image/bt/* "$D/sys/bt/"
cp "$PX_ROOT"/image/wlan/* "$D/sys/wlan/"
: > "$D/sys/log.txt"		# the log is on as long as this file is there
mcopy -s -i "$P" "$D" ::	# for a card whose data partition is made anew
for g in ${TESTGAMES:-}; do cp "$g" "$D/games/"; done
if [[ -n ${TESTINI:-} ]]; then cp "$TESTINI" "$D/sys/pipsx.ini"; fi
if [[ $DATA_MB != 0 ]]; then
	T=$WORK/build/mkdata; mkdir -p "$T"
	cp "$WORK"/circle4/addon/fatfs/{ff.c,ff.h,ffconf.h,ffunicode.c,diskio.h} "$T/"
	sed -i 's/^#define FF_FS_REENTRANT.*/#define FF_FS_REENTRANT 0/' "$T/ffconf.h"
	cc -O2 -w -I"$T" -o "$T/mkdata" "$PX_ROOT/scripts/mkdata.c" "$T/ff.c" "$T/ffunicode.c"
	"$T/mkdata" "$IMG" "$D"
fi
[[ -n ${NOZIP:-} ]] || (cd "$OUT" && 7z a -tzip -mx=9 -bd "$NAME.zip" "$NAME.img") >/dev/null
if [[ -z ${NOZIP:-} ]]; then		# zip: every Windows opens it (7z is 0.2 MB smaller, but Windows 10 cannot)
	U="$OUT/Update PiPSX v$VERSION.zip"
	rm -f "$OUT"/Update\ PiPSX*
	7z a -tzip -mx=9 -bd "$U" "${K[@]}" >/dev/null
	ls -l "$U"
fi
ls -l "$OUT/$NAME".*

#!/usr/bin/env bash
# Build the SD card image: a small FAT32 boot partition and the exFAT data partition
# (DATA_MB, 600 MB), ready for games to be copied onto it on a computer.
# DATA_MB=0: without it; the Pi then makes one at the first start, over the whole card.
# For tests: TESTGAMES="file file" puts games on it, TESTINI=file the settings.
set -euo pipefail
. "$(dirname "$0")/env.sh"
NAME=${NAME:-PiPSX-v$VERSION}
OUT=$WORK/out; IMG=$OUT/$NAME.img; FW=$WORK/firmware
K=$WORK/build/rpi4/kernel8-rpi4.img
grep -qa "PiPSX v$VERSION" "$K" || { echo "$K is not v$VERSION: build it first" >&2; exit 1; }
mkdir -p "$OUT"; rm -f "$IMG" "$IMG.zip"
DATA_MB=${DATA_MB:-600}
truncate -s $((128 + DATA_MB))M "$IMG"
if [[ $DATA_MB != 0 ]]; then
	parted -s "$IMG" mklabel msdos mkpart primary fat32 1MiB 128MiB mkpart primary ntfs 128MiB 100% set 1 boot on 2>/dev/null
else
	parted -s "$IMG" mklabel msdos mkpart primary fat32 1MiB 100% set 1 boot on 2>/dev/null
fi
P="$IMG@@1M"
mformat -i "$P" -F -v PIPSXBOOT ::
mcopy -i "$P" "$FW"/{start4.elf,fixup4.dat,LICENCE.broadcom,COPYING.linux} "$FW"/bcm2711*.dtb ::
mcopy -i "$P" "$PX_ROOT"/image/{config.txt,hdmi.txt,cmdline.txt,README.txt} "$PX_ROOT/LICENSE" ::
mcopy -i "$P" "$K" ::
D=$(mktemp -d)/data; trap 'rm -rf "${D%/data}"' EXIT
mkdir -p "$D"/{games,bios,saves,states,scr,sys/bt,sys/wlan}
cp "$PX_ROOT/image/README.txt" "$D/"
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
[[ -n ${NOZIP:-} ]] || (cd "$OUT" && python3 -c "import zipfile; zipfile.ZipFile('$NAME.img.zip','w',zipfile.ZIP_DEFLATED,compresslevel=9).write('$NAME.img')")
ls -l "$OUT/$NAME".*

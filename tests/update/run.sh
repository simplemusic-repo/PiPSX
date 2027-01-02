#!/usr/bin/env bash
# The update from the menu on Linux: the real update.c with a small card image and FatFs. Everything goes
# right, then the power goes away before every single write to the card (or every EVERY-th), and the card must
# start each time. Needs mtools, dosfstools. EVERY=1 DOUBLE=1: all of it, takes long
set -euo pipefail
H=$(cd "$(dirname "$0")" && pwd); R=$H/../..; N=$R/kernel/net; F=$R/work/circle4/addon; W=$(mktemp -d); trap 'rm -rf "$W"' EXIT
mkdir -p "$W/inc" "$W/o"; ln -s "$F/fatfs" "$W/inc/fatfs"; V=$(sed 's/^v//' "$R/VERSION")
O="-g -O1 -w -fsanitize=address,undefined -DBM_NET_HOST_TEST -DBM_FAT_HOST_TEST -DRASPPI=4 -DBM_VERSION=\"$V\" -I$R/tests/net -I$W/inc -I$N"
for f in $N/{update,inflate,bootfat,crypto}.c $F/fatfs/ff.c $F/fatfs/ffunicode.c; do gcc $O -c "$f" -o "$W/o/$(basename "$f").o"; done
g++ -std=gnu++17 -fpermissive $O "$N/fat.cpp" "$H/updhost.cpp" "$W"/o/*.o -o "$W/upd"
python3 -I "$H/power.py" "$W" "$V" "${EVERY:-7}"

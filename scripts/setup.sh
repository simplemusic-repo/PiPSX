#!/usr/bin/env bash
# Fetch compiler, Circle, PCSX-ReARMed and the Pi firmware (all pinned) into
# work/ and build Circle for the Pi 4/400 and the Pi 3/Zero 2 W.
# Re-running skips what is there. Needs: git, curl, make, python3, mtools, parted, 7z.
set -euo pipefail
. "$(dirname "$0")/env.sh"
CIRCLE_REV=7a81e1b480fe7d19fc1fc695b89bff0a0848f44b
PCSX_REV=e18c57469424764a191275868fa292da5899cb42
FW_REV=0641c5bf25d185d5bf25d8dcafd1da6dc8fdbf68
mkdir -p "$WORK/toolchain"

if [[ ! -x $TOOLCHAIN/bin/aarch64-none-elf-gcc ]]; then
	curl -fsSL "https://github.com/xpack-dev-tools/aarch64-none-elf-gcc-xpack/releases/download/v$XPACK_VER/xpack-aarch64-none-elf-gcc-$XPACK_VER-linux-x64.tar.gz" \
		| tar xz -C "$WORK/toolchain"
fi

LIBS="lib lib/usb lib/input lib/fs lib/fs/fat lib/sound lib/sched addon/SDCard addon/fatfs"
for r in 3 4; do
	C=$WORK/circle$r
	if [[ ! -d $C ]]; then
		rm -rf "$C.tmp"
		git clone -q https://github.com/rsta2/circle.git "$C.tmp"
		git -C "$C.tmp" -c advice.detachedHead=false checkout -q "$CIRCLE_REV"
		for p in "$PX_ROOT"/patches/circle/*.patch; do git -C "$C.tmp" apply "$p"; done
		mv "$C.tmp" "$C"
	fi
	(cd "$C" && ./configure -f -r "$r" -p aarch64-none-elf- --kernel-max-size 96 -d ARM_ALLOW_MULTI_CORE >/dev/null)
	if [[ $r = 3 ]]; then		# two errors of the Cortex-A53
		printf 'ARCHCPU = -mcpu=cortex-a53 -mlittle-endian -mfix-cortex-a53-835769 -mfix-cortex-a53-843419\nLDFLAGS += --fix-cortex-a53-835769 --fix-cortex-a53-843419\n' >> "$C/Config.mk"
	fi
	for d in $LIBS; do make -s -j"$(nproc)" -C "$C/$d"; done
done

# the emulator core
if [[ ! -d $WORK/pcsx ]]; then
	rm -rf "$WORK/pcsx.tmp"; git init -q "$WORK/pcsx.tmp"
	git -C "$WORK/pcsx.tmp" remote add origin https://github.com/libretro/pcsx_rearmed.git
	git -C "$WORK/pcsx.tmp" fetch -q --depth 1 origin "$PCSX_REV"
	git -C "$WORK/pcsx.tmp" -c advice.detachedHead=false checkout -q FETCH_HEAD
	for p in "$PX_ROOT"/patches/pcsx/*.patch; do git -C "$WORK/pcsx.tmp" apply "$p"; done
	mv "$WORK/pcsx.tmp" "$WORK/pcsx"
fi

if [[ ! -f $WORK/firmware/bcm2710-rpi-3-b.dtb ]]; then
	rm -rf "$WORK/fwrepo"
	git init -q "$WORK/fwrepo"
	git -C "$WORK/fwrepo" remote add origin https://github.com/raspberrypi/firmware.git
	git -C "$WORK/fwrepo" config core.sparseCheckout true
	printf '%s\n' boot/start4.elf boot/fixup4.dat boot/LICENCE.broadcom boot/COPYING.linux \
		boot/bcm2711-rpi-4-b.dtb boot/bcm2711-rpi-400.dtb boot/bcm2711-rpi-cm4.dtb \
		boot/bootcode.bin boot/start.elf boot/fixup.dat boot/bcm2710-rpi-3-b.dtb boot/bcm2710-rpi-3-b-plus.dtb \
		boot/bcm2710-rpi-zero-2-w.dtb boot/bcm2710-rpi-cm3.dtb \
		> "$WORK/fwrepo/.git/info/sparse-checkout"
	git -C "$WORK/fwrepo" fetch -q --depth 1 --filter=blob:none origin "$FW_REV"
	git -C "$WORK/fwrepo" checkout -q FETCH_HEAD
	mkdir -p "$WORK/firmware"
	cp "$WORK/fwrepo/boot/"*.* "$WORK/firmware/"
	rm -rf "$WORK/fwrepo"
fi
echo "setup done"

#!/usr/bin/env bash
# Build kernel8-rpi4.img (Pi 4 / 400) and kernel8.img (Pi 3, for tests in QEMU).
set -euo pipefail
. "$(dirname "$0")/env.sh"
for r in ${MODELS:-4 3}; do
	B=$WORK/build/rpi$r; mkdir -p "$B/core"
	[[ $r == 4 ]] && CPU=cortex-a72 || CPU=cortex-a53
	make -s -j"$(nproc)" -C "$B/core" -f "$PX_ROOT/core/Makefile" ROOT="$PX_ROOT" PCSX="$WORK/pcsx" \
		PREFIX=aarch64-none-elf- CPU=$CPU VERSION="$VERSION" core.o
	rm -f "$B/kernel.o"		# the version is compiled in
	make -s -j"$(nproc)" -C "$B" -f "$PX_ROOT/kernel/Makefile" SRC="$PX_ROOT/kernel" \
		CIRCLEHOME="$WORK/circle$r" CORE="$B/core/core.o" VERSION="$VERSION"
done
ls -l "$WORK"/build/rpi*/kernel8*.img

#!/usr/bin/env bash
# Build kernel8-rpi4.img (Pi 4 / 400) and kernel8.img (Pi 3, 3+, Zero 2 W; also for tests in QEMU).
set -euo pipefail
. "$(dirname "$0")/env.sh"

# The makefiles do not notice changed settings: then nothing old may stay, or parts
# built with and without the threads end up in one kernel (v0.01: a black screen).
KEY=$(cat "$PX_ROOT"/core/Makefile "$PX_ROOT"/kernel/Makefile "$PX_ROOT"/scripts/build-kernel.sh "$PX_ROOT"/core/include/*.h \
	"$WORK"/pcsx/Makefile "$WORK"/pcsx/Makefile.libretro "$WORK"/circle?/Config.mk | sha256sum; git -C "$WORK/pcsx" rev-parse HEAD)
[[ $(cat "$WORK/build/key" 2>/dev/null) == "$KEY" ]] || rm -rf "$WORK"/build/{core3,core4,rpi3,rpi4}
mkdir -p "$WORK/build"; echo "$KEY" > "$WORK/build/key"

for r in ${MODELS:-4 3}; do
	C=$WORK/build/core$r; mkdir -p "$C"
	if [[ $r = 3 ]]; then		# with the ways round two errors of this processor; and it is slower: other defaults
		CPU=cortex-a53; X="-mfix-cortex-a53-835769 -mfix-cortex-a53-843419"; M=-DPX_SLOW
	else CPU=cortex-a72; X=; M=; fi
	make -s -j"$(nproc)" -C "$C" -f "$PX_ROOT/core/Makefile" ROOT="$PX_ROOT" PCSX="$WORK/pcsx" \
		PREFIX=aarch64-none-elf- CPU=$CPU CPUEXTRA="$X" MODELDEF="$M" VERSION="$VERSION" core.o
	for f in gpu_async_thread spu_worker_thread; do		# all the threads in it?
		aarch64-none-elf-nm "$C/core-all.o" | grep " t $f" >/dev/null || { echo "$f is missing" >&2; exit 1; }
	done
	aarch64-none-elf-nm "$C/pcsx/plugins/gpulib/gpu.o" | grep "U gpu_async_sync$" >/dev/null || { echo "gpu.c without its thread" >&2; exit 1; }

	B=$WORK/build/rpi$r; mkdir -p "$B"
	rm -f "$B/kernel.o"		# the version is compiled in
	make -s -j"$(nproc)" -C "$B" -f "$PX_ROOT/kernel/Makefile" SRC="$PX_ROOT/kernel" \
		CIRCLEHOME="$WORK/circle$r" CORE="$C/core.o" VERSION="$VERSION"
done
ls -l "$WORK"/build/rpi*/kernel8*.img

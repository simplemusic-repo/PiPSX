#!/usr/bin/env bash
# Build kernel8-rpi4.img (Pi 4 / 400) and kernel8.img (Pi 3, for tests in QEMU).
# Both get the same emulator core, so that a test tests what runs on the Pi 4.
set -euo pipefail
. "$(dirname "$0")/env.sh"

# The makefiles do not notice changed settings: then nothing old may stay, or parts
# built with and without the threads end up in one kernel (v0.01: a black screen).
KEY=$(cat "$PX_ROOT"/core/Makefile "$PX_ROOT"/kernel/Makefile "$PX_ROOT"/scripts/build-kernel.sh "$PX_ROOT"/core/include/*.h \
	"$WORK"/pcsx/Makefile "$WORK"/pcsx/Makefile.libretro | sha256sum; git -C "$WORK/pcsx" rev-parse HEAD)
[[ $(cat "$WORK/build/key" 2>/dev/null) == "$KEY" ]] || rm -rf "$WORK"/build/{core,rpi3,rpi4}
C=$WORK/build/core; mkdir -p "$C"
echo "$KEY" > "$WORK/build/key"

make -s -j"$(nproc)" -C "$C" -f "$PX_ROOT/core/Makefile" ROOT="$PX_ROOT" PCSX="$WORK/pcsx" \
	PREFIX=aarch64-none-elf- CPU=cortex-a72 VERSION="$VERSION" core.o
for f in gpu_async_thread spu_worker_thread; do		# all the threads in it?
	aarch64-none-elf-nm "$C/core-all.o" | grep " t $f" >/dev/null || { echo "$f is missing" >&2; exit 1; }
done
aarch64-none-elf-nm "$C/pcsx/plugins/gpulib/gpu.o" | grep "U gpu_async_sync$" >/dev/null || { echo "gpu.c without its thread" >&2; exit 1; }

for r in ${MODELS:-4 3}; do
	B=$WORK/build/rpi$r; mkdir -p "$B"
	rm -f "$B/kernel.o"		# the version is compiled in
	make -s -j"$(nproc)" -C "$B" -f "$PX_ROOT/kernel/Makefile" SRC="$PX_ROOT/kernel" \
		CIRCLEHOME="$WORK/circle$r" CORE="$C/core.o" VERSION="$VERSION"
done
ls -l "$WORK"/build/rpi*/kernel8*.img

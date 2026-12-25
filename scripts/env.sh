# Shared paths. Source this file; override any variable beforehand.
PX_ROOT=${PX_ROOT:-$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)}
WORK=${WORK:-$PX_ROOT/work}			# toolchain, Circle, build output (not in git)
XPACK_VER=14.2.1-1.1
TOOLCHAIN=${TOOLCHAIN:-$WORK/toolchain/xpack-aarch64-none-elf-gcc-$XPACK_VER}
VERSION=$(tr -d ' \r\n' < "$PX_ROOT/VERSION")
export PATH=$TOOLCHAIN/bin:$PATH

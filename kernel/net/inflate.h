/* inflate.h - only the unpacker and the CRC-32 of miniz (MIT,
 * miniz), for update.c. SPDX-License-Identifier: MIT */
#ifndef BM_INFLATE_H
#define BM_INFLATE_H
#define MINIZ_NO_STDIO
#define MINIZ_NO_TIME
#define MINIZ_NO_ARCHIVE_APIS
#define MINIZ_NO_DEFLATE_APIS
#define MINIZ_NO_ZLIB_APIS
#define MINIZ_NO_MALLOC
#define MINIZ_USE_UNALIGNED_LOADS_AND_STORES 0
#include "miniz/miniz.h"
#endif

//
// storage.h -- SD card: the image has a small FAT32 boot partition. At the
// first start an exFAT data partition (PIPSX) is made over the rest of the
// card and the folders in data/ (games, bios, saves, states, scr, sys) are moved there.
// "SD:" is the data partition, "SD2:" the boot partition.
//
#ifndef _storage_h
#define _storage_h

#include <circle/types.h>
#include <circle/device.h>

typedef void TStorageProgress (const char *pText);

// false: no usable card. pProgress is called at the first start only.
bool StorageInit (CDevice *pCard, u64 ullCardSize, TStorageProgress *pProgress);

// after StorageInit(): boot partition as "SD2:", for hdmi.txt
bool StorageMountBoot (void);
// hdmi.txt, which config.txt includes: true if it was another one and is pText now
bool StorageHDMI (const char *pText);
void StorageClose (void);	// before switching off

// whole file into pBuffer; -1 if it is missing or larger than nMax
int StorageLoad (const char *pPath, void *pBuffer, unsigned nMax);
bool StorageSave (const char *pPath, const void *pBuffer, unsigned nSize);

#endif

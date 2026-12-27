// DifNif USB chip: the USB drive's made-up FAT16 filesystem
//
// This file is part of a fork of DifNif; CERN-OHL-S-2.0.
#ifndef GHOSTFAT_H
#define GHOSTFAT_H

#include <stdint.h>

#define FAT_SECTOR      512u
#define FAT_SECTORS     32768u      // 16 MB, as far as the computer knows

// Makes one 512-byte sector of a drive holding only INFO.TXT, whose text is
// "info" (up to 2048 characters).
void ghostfat_read(uint32_t lba, uint8_t *buf, const char *info);

#endif

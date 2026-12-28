// DifNif USB chip: the USB drive's made-up FAT16 filesystem
//
// There is no storage behind the drive. Reads get an empty FAT16 volume with
// one text file, made up as they're asked for; writes go to loader.c, which
// keeps the UF2 blocks of an FPGA image and ignores the rest.
//
// Copyright (c) 2026 thenetworkinglab
// SPDX-License-Identifier: CERN-OHL-S-2.0 OR GPL-2.0-or-later

#include "ghostfat.h"

#include <string.h>

#define RESERVED        1u
#define FATS            2u
#define FAT_LEN         33u         // sectors in each FAT
#define ROOT_ENTRIES    64u
#define ROOT_LEN        (ROOT_ENTRIES * 32u / FAT_SECTOR)
#define CLUSTER         4u          // sectors: 2 KB
#define ROOT_START      (RESERVED + FATS * FAT_LEN)
#define DATA_START      (ROOT_START + ROOT_LEN)

static void put16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *p, uint32_t v) { put16(p, v); put16(p + 2, v >> 16); }

void ghostfat_read(uint32_t lba, uint8_t *b, const char *info)
{
    size_t len = strlen(info);
    if (len > CLUSTER * FAT_SECTOR) len = CLUSTER * FAT_SECTOR;
    memset(b, 0, FAT_SECTOR);

    if (lba == 0) {
        memcpy(b, "\xEB\x3C\x90MSDOS5.0", 11);
        put16(b + 11, FAT_SECTOR);
        b[13] = CLUSTER;
        put16(b + 14, RESERVED);
        b[16] = FATS;
        put16(b + 17, ROOT_ENTRIES);
        put16(b + 19, FAT_SECTORS);
        b[21] = 0xF8;
        put16(b + 22, FAT_LEN);
        put16(b + 24, 63);              // sectors per track, heads: any value
        put16(b + 26, 255);
        b[36] = 0x80;
        b[38] = 0x29;
        put32(b + 39, 0xD1F40001);      // volume serial number
        memcpy(b + 43, "DIFNIF     FAT16   ", 19);
        b[510] = 0x55;
        b[511] = 0xAA;
    } else if (lba < ROOT_START) {
        if ((lba - RESERVED) % FAT_LEN == 0) {
            put16(b, 0xFFF8);
            put16(b + 2, 0xFFFF);
            put16(b + 4, 0xFFFF);       // cluster 2: INFO.TXT, one cluster
        }
    } else if (lba == ROOT_START) {
        memcpy(b, "DIFNIF     ", 11);
        b[11] = 0x08;                   // volume label
        uint8_t *e = b + 32;
        memcpy(e, "INFO    TXT", 11);
        e[11] = 0x01;                   // read-only
        put16(e + 24, (2026 - 1980) << 9 | 12 << 5 | 26);
        put16(e + 26, 2);               // first cluster
        put32(e + 28, (uint32_t)len);
    } else if (lba >= DATA_START && lba < DATA_START + CLUSTER) {
        size_t at = (lba - DATA_START) * FAT_SECTOR;
        if (at < len) memcpy(b, info + at, len - at < FAT_SECTOR ? len - at : FAT_SECTOR);
    }
}

// DifNif USB chip: the USB drives (TinyUSB's mass storage callbacks)
//
// Drive 0, DIFNIF, takes FPGA images (loader.c). Drive 1, on Rev P3 only, is
// the SD card, while the FPGA has lent it to us (share.c); the rest of the
// time it's a card reader with no card in it.
//
// Copyright (c) 2026 thenetworkinglab
// SPDX-License-Identifier: CERN-OHL-S-2.0 OR GPL-2.0-or-later

#include "drives.h"

#include <stdio.h>
#include <string.h>

#include "tusb.h"

#include "ghostfat.h"
#include "loader.h"
#if DIFNIF_P3
#include "sdcard.h"
#include "share.h"
#endif

enum { DRIVE_IMAGE, DRIVE_CARD };

static uint32_t t_write;            // the last write to the image drive
static bool drive_out;              // pretending its disk has been taken out
static uint32_t t_out;

static const char *info_text(void)
{
    static char text[1024];
    snprintf(text, sizeof text,
             "DifNif\r\n"
             "======\r\n\r\n"
             "To program the FPGA, copy a .uf2 image onto this drive.\r\n"
             "Make one with tools/bin2uf2.py.\r\n\r\n"
#if DIFNIF_P3
             "While the PS/2 is off, the SD card is a drive too. Eject it before\r\n"
             "you turn the PS/2 on.\r\n\r\n"
#endif
             "Last load:  %s\r\n"
             "FPGA:       %s\r\n"
             "Firmware:   built " __DATE__ "\r\n",
             loader_message(), hw_fpga_running() ? "running" : "not running (CDONE is low)");
    return text;
}

// TinyUSB says "no disk" after any failed read or write, and the computer
// would drop the drive. These keep the real reason for the computer to read
static uint8_t why_key, why_code;

static int32_t fail_transfer(uint8_t key, uint8_t code)
{
    why_key = key;
    why_code = code;
    return -1;
}

int32_t tud_msc_request_sense_cb(uint8_t lun, void *buffer, uint16_t bufsize)
{
    scsi_sense_fixed_resp_t *r = buffer;
    (void)lun; (void)bufsize;
    if (why_key) {
        r->sense_key = why_key & 0x0F;
        r->add_sense_code = why_code;
        r->add_sense_qualifier = 0;
        why_key = 0;
    }
    return sizeof *r;
}

uint8_t tud_msc_get_maxlun_cb(void)
{
#if DIFNIF_P3
    return 2;
#else
    return 1;
#endif
}

void tud_msc_inquiry_cb(uint8_t lun, uint8_t vendor[8], uint8_t product[16], uint8_t rev[4])
{
    memcpy(vendor, "DifNif  ", 8);
    memcpy(product, lun == DRIVE_IMAGE ? "FPGA image      " : "SD card         ", 16);
    memcpy(rev, "1.0 ", 4);
}

bool tud_msc_test_unit_ready_cb(uint8_t lun)
{
#if DIFNIF_P3
    if (lun == DRIVE_CARD && share_card_ready()) return true;
#endif
    if (lun == DRIVE_IMAGE && !drive_out) return true;
    tud_msc_set_sense(lun, SCSI_SENSE_NOT_READY, 0x3A, 0x00);       // no medium
    return false;
}

void tud_msc_capacity_cb(uint8_t lun, uint32_t *count, uint16_t *size)
{
    *size = FAT_SECTOR;
    *count = lun == DRIVE_IMAGE ? FAT_SECTORS : 0;
#if DIFNIF_P3
    if (lun == DRIVE_CARD && share_card_ready()) *count = sd_blocks();
#endif
}

bool tud_msc_is_writable_cb(uint8_t lun)
{
#if DIFNIF_P3
    if (lun == DRIVE_CARD) return !share_card_ready() || sd_writable();
#endif
    (void)lun;
    return true;
}

// "Eject" on the computer: the FPGA gets its card back
bool tud_msc_start_stop_cb(uint8_t lun, uint8_t power_condition, bool start, bool load_eject)
{
    (void)power_condition;
#if DIFNIF_P3
    if (lun == DRIVE_CARD && load_eject && !start) share_eject();
#endif
    (void)lun; (void)start; (void)load_eject;
    return true;
}

#if DIFNIF_P3
// TinyUSB's buffer holds whole blocks, so transfers start and end on them
static int32_t card_transfer(bool write, uint32_t lba, uint32_t offset, uint8_t *buf, uint32_t n)
{
    if (!share_card_ready()) return fail_transfer(SCSI_SENSE_NOT_READY, 0x3A);
    if (offset || n % FAT_SECTOR || !n) return fail_transfer(SCSI_SENSE_ILLEGAL_REQUEST, 0x24);
    n /= FAT_SECTOR;
    if (n > sd_blocks() || lba > sd_blocks() - n)
        return fail_transfer(SCSI_SENSE_ILLEGAL_REQUEST, 0x21);
    if (write ? sd_write(lba, buf, n) : sd_read(lba, buf, n)) return (int32_t)(n * FAT_SECTOR);
    if (!share_card_ready()) return fail_transfer(SCSI_SENSE_NOT_READY, 0x3A);
    return fail_transfer(SCSI_SENSE_MEDIUM_ERROR, write ? 0x0C : 0x11);
}
#endif

int32_t tud_msc_read10_cb(uint8_t lun, uint32_t lba, uint32_t offset, void *buf, uint32_t n)
{
    static uint8_t sector[FAT_SECTOR];

    why_key = 0;
#if DIFNIF_P3
    if (lun == DRIVE_CARD) return card_transfer(false, lba, offset, buf, n);
#endif
    (void)lun;
    lba += offset / FAT_SECTOR;
    offset %= FAT_SECTOR;
    if (lba >= FAT_SECTORS) return fail_transfer(SCSI_SENSE_ILLEGAL_REQUEST, 0x21);
    if (n > FAT_SECTOR - offset) n = FAT_SECTOR - offset;
    ghostfat_read(lba, sector, info_text());
    memcpy(buf, sector + offset, n);
    return (int32_t)n;
}

int32_t tud_msc_write10_cb(uint8_t lun, uint32_t lba, uint32_t offset, uint8_t *buf, uint32_t n)
{
    static uint8_t sector[FAT_SECTOR];

    why_key = 0;
#if DIFNIF_P3
    if (lun == DRIVE_CARD) return card_transfer(true, lba, offset, buf, n);
#endif
    (void)lun;
    lba += offset / FAT_SECTOR;
    offset %= FAT_SECTOR;
    if (lba >= FAT_SECTORS) return fail_transfer(SCSI_SENSE_ILLEGAL_REQUEST, 0x21);
    if (n > FAT_SECTOR - offset) n = FAT_SECTOR - offset;
    memcpy(sector + offset, buf, n);
    t_write = hw_ms();
    if (offset + n == FAT_SECTOR) loader_sector(sector);
    return (int32_t)n;
}

int32_t tud_msc_scsi_cb(uint8_t lun, uint8_t const cmd[16], void *buf, uint16_t n)
{
    (void)buf; (void)n;
    if (cmd[0] == 0x35) return 0;       // SYNCHRONIZE CACHE: every write is already done
    tud_msc_set_sense(lun, SCSI_SENSE_ILLEGAL_REQUEST, 0x20, 0x00);
    return -1;
}

// After a load, take the image drive's "disk" out and put it back once the
// computer has finished writing, so that it reads the new INFO.TXT and
// forgets the file it thinks it stored
void drives_poll(void)
{
    static unsigned seen;
    uint32_t now = hw_ms();

    if (loader_changes() != seen && !drive_out && now - t_write > 1500) {
        seen = loader_changes();
        drive_out = true;
        t_out = now;
    } else if (drive_out && now - t_out > 2500) {
        drive_out = false;
    }
}

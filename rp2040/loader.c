// DifNif USB chip: FPGA image loader (hardware-independent part)
//
// Copyright (c) 2026 thenetworkinglab
// SPDX-License-Identifier: CERN-OHL-S-2.0 OR GPL-2.0-or-later

#include "loader.h"

#include <stdio.h>
#include <string.h>

#define UF2_MAGIC0      0x0A324655u
#define UF2_MAGIC1      0x9E5D5157u
#define UF2_MAGIC2      0x0AB16F30u
#define UF2_NOT_MAIN    0x00000001u
#define UF2_HAS_FAMILY  0x00002000u

#define STALL_MS        5000    // no new block for this long: give up
#define START_MS        1000    // the FPGA loads itself in about 0.25 s
#define QUIET_MS        1000    // after a load, ignore stray blocks for this long

static enum loader_state state = LD_IDLE;
static char message[120] = "No image loaded since power-on.";
static unsigned changes;

static uint32_t total, received, t_last, t_end;
static uint8_t have[UF2_MAX_BLOCKS / 8];                        // blocks written
static uint8_t erased[FPGA_FLASH_SIZE / FLASH_SECTOR / 8];      // sectors erased

static bool bit_get(const uint8_t *map, uint32_t i) { return map[i / 8] >> (i % 8) & 1; }
static void bit_set(uint8_t *map, uint32_t i) { map[i / 8] |= (uint8_t)(1u << (i % 8)); }

static uint32_t le32(const uint8_t *p)
{
    return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

// ---- The configuration flash ----

static void flash_cmd(uint8_t op)
{
    hw_flash_cs(true);
    hw_flash_xfer(&op, NULL, 1);
    hw_flash_cs(false);
}

static void flash_addr_cmd(uint8_t op, uint32_t addr)     // leaves CS# low
{
    uint8_t c[4] = { op, (uint8_t)(addr >> 16), (uint8_t)(addr >> 8), (uint8_t)addr };
    hw_flash_cs(true);
    hw_flash_xfer(c, NULL, 4);
}

static uint8_t flash_status(void)
{
    uint8_t tx[2] = { 0x05, 0 }, rx[2];
    hw_flash_cs(true);
    hw_flash_xfer(tx, rx, 2);
    hw_flash_cs(false);
    return rx[1];
}

static bool flash_wait(uint32_t ms)
{
    uint32_t t0 = hw_ms();
    while (flash_status() & 0x01) {
        if (hw_ms() - t0 > ms) return false;
        hw_wait_us(50);
    }
    return true;
}

// Wake the flash (the FPGA leaves it in deep power-down), check it answers,
// and clear its block protection, which is on at every power-up.
static bool flash_open(void)
{
    uint8_t tx[4] = { 0x9F, 0, 0, 0 }, id[4];

    flash_cmd(0xAB);                        // release from deep power-down
    hw_wait_us(100);
    flash_cmd(0x66);                        // reset enable, reset
    flash_cmd(0x99);
    hw_wait_us(200);
    hw_flash_cs(true);
    hw_flash_xfer(tx, id, 4);
    hw_flash_cs(false);
    if ((id[1] == 0x00 && id[2] == 0x00) || (id[1] == 0xFF && id[2] == 0xFF)) {
        snprintf(message, sizeof message,
                 "FAILED: the FPGA's flash doesn't answer. Check the wiring.");
        return false;
    }
    if (!flash_wait(500)) goto stuck;
    static const uint8_t wrsr[2] = { 0x01, 0x00 };  // clear the protection bits, as iceprog -p
    flash_cmd(0x06);                        // write enable
    hw_flash_cs(true);
    hw_flash_xfer(wrsr, NULL, 2);
    hw_flash_cs(false);
    if (!flash_wait(500)) goto stuck;
    if (flash_status() & 0x3C) {
        snprintf(message, sizeof message,
                 "FAILED: the FPGA's flash (ID %02X %02X %02X) stays write-protected.",
                 id[1], id[2], id[3]);
        return false;
    }
    return true;
stuck:
    snprintf(message, sizeof message,
             "FAILED: the FPGA's flash (ID %02X %02X %02X) stays busy.", id[1], id[2], id[3]);
    return false;
}

static bool flash_erase_sector(uint32_t addr)
{
    flash_cmd(0x06);
    flash_addr_cmd(0x20, addr);
    hw_flash_cs(false);
    return flash_wait(1000);
}

static bool flash_write_page(uint32_t addr, const uint8_t *data)
{
    uint8_t back[FLASH_PAGE];

    flash_cmd(0x06);
    flash_addr_cmd(0x02, addr);
    hw_flash_xfer(data, NULL, FLASH_PAGE);
    hw_flash_cs(false);
    if (!flash_wait(100)) return false;
    flash_addr_cmd(0x03, addr);
    hw_flash_xfer(NULL, back, FLASH_PAGE);
    hw_flash_cs(false);
    return memcmp(back, data, FLASH_PAGE) == 0;
}

// ---- Loading ----

static void finish(enum loader_state s)
{
    state = s;
    t_end = hw_ms();
    changes++;
}

static void fail(void)
{
    hw_flash_release();
    finish(LD_FAILED);
}

static bool begin(uint32_t blocks)
{
    if (!hw_board_powered()) {
        snprintf(message, sizeof message, "FAILED: the board has no power.");
        finish(LD_FAILED);
        return false;
    }
    total = blocks;
    received = 0;
    memset(have, 0, sizeof have);
    memset(erased, 0, sizeof erased);
    state = LD_LOADING;
    snprintf(message, sizeof message, "Loading...");
    hw_flash_take();
    if (!flash_open()) {
        fail();
        return false;
    }
    return true;
}

void loader_sector(const uint8_t *d)
{
    if (le32(d) != UF2_MAGIC0 || le32(d + 4) != UF2_MAGIC1 || le32(d + 508) != UF2_MAGIC2)
        return;                             // the filesystem's own sectors, other files
    uint32_t flags = le32(d + 8), addr = le32(d + 12), size = le32(d + 16);
    uint32_t block = le32(d + 20), blocks = le32(d + 24), family = le32(d + 28);

    if (flags & UF2_NOT_MAIN) return;
    if (state == LD_STARTING) return;
    // The rest of a file that failed, or a computer repeating itself
    if ((state == LD_OK || state == LD_FAILED) && hw_ms() - t_end < QUIET_MS) {
        t_end = hw_ms();
        return;
    }
    if (!(flags & UF2_HAS_FAMILY) || family != UF2_FAMILY_DIFNIF || size != FLASH_PAGE ||
        blocks == 0 || blocks > UF2_MAX_BLOCKS || block >= blocks || addr != block * FLASH_PAGE) {
        if (state == LD_LOADING) return;    // not part of the image being loaded
        snprintf(message, sizeof message,
                 "FAILED: not an FPGA image for this board. Make one with tools/bin2uf2.py.");
        finish(LD_FAILED);
        return;
    }
    if (state != LD_LOADING) {
        if (!begin(blocks)) return;
    } else if (blocks != total) {
        snprintf(message, sizeof message, "FAILED: two images at once. Copy one at a time.");
        fail();
        return;
    }
    t_last = hw_ms();
    if (bit_get(have, block)) return;

    uint32_t sector = addr / FLASH_SECTOR;
    if (!bit_get(erased, sector)) {
        if (!flash_erase_sector(sector * FLASH_SECTOR)) {
            snprintf(message, sizeof message, "FAILED: the flash didn't erase at 0x%05lX.",
                     (unsigned long)addr);
            fail();
            return;
        }
        bit_set(erased, sector);
    }
    if (!flash_write_page(addr, d + 32)) {
        snprintf(message, sizeof message, "FAILED: the flash read back wrong at 0x%05lX.",
                 (unsigned long)addr);
        fail();
        return;
    }
    bit_set(have, block);
    t_last = hw_ms();
    if (++received == total) {
        hw_flash_release();
        state = LD_STARTING;
        t_end = hw_ms();
    }
}

void loader_poll(void)
{
    if (state == LD_LOADING && hw_ms() - t_last > STALL_MS) {
        snprintf(message, sizeof message,
                 "FAILED: only %lu of %lu blocks arrived. Copy the file again.",
                 (unsigned long)received, (unsigned long)total);
        fail();
    } else if (state == LD_STARTING) {
        if (hw_fpga_running()) {
            snprintf(message, sizeof message,
                     "OK: %lu KB written and checked, and the FPGA is running.",
                     (unsigned long)(total * FLASH_PAGE + 1023) / 1024);
            finish(LD_OK);
        } else if (hw_ms() - t_end > START_MS) {
            snprintf(message, sizeof message,
                     "FAILED: written and checked, but the FPGA didn't start (CDONE is low).");
            finish(LD_FAILED);
        }
    }
}

enum loader_state loader_state(void) { return state; }
const char *loader_message(void) { return message; }
unsigned loader_changes(void) { return changes; }

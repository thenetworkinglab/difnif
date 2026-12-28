// DifNif USB chip: the SD card
//
// Version 2.0 and later cards (all of 4 GB and up, and most smaller ones),
// as the FPGA's own firmware wants (fw/sd.c). Start-up begins with CMD0, so
// it works from whatever state the FPGA left the card in, and the FPGA does
// the same when it gets the card back.
//
// Copyright (c) 2026 thenetworkinglab
// SPDX-License-Identifier: CERN-OHL-S-2.0 OR GPL-2.0-or-later

#include "sdcard.h"

#include "hardware/timer.h"
#include "sdio.h"

// The card status bits that mean trouble
#define ST_OUT_OF_RANGE 0x80000000u
#define ST_ILLEGAL      0x00400000u
#define ST_ERRORS       0xFDF98008u
#define ST_STATE(s)     ((s) >> 9 & 15)
#define STATE_TRAN      4

#define READ_US         200000u         // the specification says 100 ms at most
#define BUSY_US         600000u         // and 250 ms, or 500 for the largest cards

enum {                                  // sd_error()
    E_NONE, E_NO_CARD, E_NOT_READY, E_START, E_SIZE,
    E_COMMAND = 16, E_STATUS, E_READ_TIMEOUT, E_READ_CRC, E_WRITE_REFUSED, E_BUSY,
};
static unsigned error;
static uint32_t blocks, rca, status;
static bool high_capacity, writable;
static uint8_t resp[RESP_136];

static bool fail(unsigned e) { error = e; return false; }

// ---- Commands ----

static uint8_t crc7(const uint8_t *p, unsigned n)
{
    uint8_t c = 0;
    while (n--) {
        c ^= *p++;
        for (int i = 0; i < 8; i++) c = (uint8_t)(c & 0x80 ? c << 1 ^ 0x12 : c << 1);
    }
    return c | 1;                       // with the end bit
}

static uint32_t resp_word(void)
{
    return (uint32_t)resp[1] << 24 | (uint32_t)resp[2] << 16 | (uint32_t)resp[3] << 8 | resp[4];
}

static bool good_r1(uint8_t idx, uint32_t ignore)
{
    if (resp[0] != idx || resp[5] != crc7(resp, 5)) return fail(E_COMMAND);
    status = resp_word();
    if (status & ST_ERRORS & ~ignore) return fail(E_STATUS);
    return true;
}

static bool command(uint8_t idx, uint32_t arg)
{
    if (!sdio_command(idx, arg, RESP_48, resp)) return fail(E_COMMAND);
    return good_r1(idx, 0);
}

static bool command_long(uint8_t idx, uint32_t arg)
{
    if (!sdio_command(idx, arg, RESP_136, resp)) return fail(E_COMMAND);
    if (resp[0] != 0x3F || resp[16] != crc7(resp + 1, 15)) return fail(E_COMMAND);
    return true;
}

// The card holds DAT0 low while it's busy, and lets go of it at a clock
static bool wait_ready(void)
{
    uint32_t t0 = time_us_32();
    do {
        sdio_clocks(32);
        if (sdio_dat0()) return true;
    } while (time_us_32() - t0 < BUSY_US);
    return fail(E_BUSY);
}

// Ends a transfer of several blocks, or one that went wrong. A card that has
// already ended it (some do at their last block) doesn't answer, and calls
// it an illegal command in its next status
static bool stop_transfer(uint32_t ignore)
{
    bool ok = sdio_command(12, 0, RESP_48, resp) && good_r1(12, ignore);
    if (!wait_ready()) return false;
    if (ok) return true;
    return sdio_command(13, rca, RESP_48, resp) && good_r1(13, ignore | ST_ILLEGAL) &&
           ST_STATE(status) == STATE_TRAN;
}

bool sd_alive(void)
{
    return blocks && command(13, rca) && ST_STATE(status) == STATE_TRAN;
}

void sd_finish(void)
{
    if (blocks) wait_ready();
    blocks = 0;                         // it isn't ours any more
}

void sd_attach(void) { blocks = 0; sdio_open(); }
void sd_detach(void) { sdio_close(); }
void sd_forget(void) { blocks = 0; }
uint32_t sd_blocks(void) { return blocks; }
bool sd_writable(void) { return writable; }
unsigned sd_error(void) { return error; }

// ---- Start-up ----

static uint32_t csd_bits(unsigned high, unsigned low)      // as the specification numbers them
{
    uint32_t v = 0;
    for (unsigned b = high + 1; b-- > low;) v = v << 1 | (resp[1 + (127 - b) / 8] >> (b % 8) & 1);
    return v;
}

static uint32_t csd_blocks(void)
{
    if (csd_bits(127, 126) == 1) return (csd_bits(69, 48) + 1) << 10;
    if (csd_bits(127, 126) == 0) {
        uint32_t shift = csd_bits(49, 47) + 2 + csd_bits(83, 80);
        return shift < 9 ? 0 : (csd_bits(73, 62) + 1) << (shift - 9);
    }
    return 0;
}

bool sd_start(void)
{
    uint32_t t0, size;
    int tries = 0;

    blocks = 0;
    sdio_fast(false);
    do {
        if (tries++ == 3) return fail(E_NO_CARD);
        sdio_clocks(96);
        sdio_command(0, 0, RESP_NONE, resp);
    } while (!sdio_command(8, 0x1AA, RESP_48, resp) ||
             resp[0] != 8 || resp[5] != crc7(resp, 5) || (resp_word() & 0xFFF) != 0x1AA);

    t0 = time_us_32();
    do {
        if (time_us_32() - t0 > 1500000) return fail(E_NOT_READY);
        if (!command(55, 0)) return false;
        if (!sdio_command(41, 0x40300000, RESP_48, resp)) return fail(E_COMMAND);
    } while (!(resp[1] & 0x80));        // its response has no CRC
    high_capacity = resp[1] >> 6 & 1;

    if (!command_long(2, 0)) return false;
    if (!sdio_command(3, 0, RESP_48, resp) || resp[0] != 3 || resp[5] != crc7(resp, 5))
        return fail(E_COMMAND);
    rca = resp_word() & 0xFFFF0000u;
    if (!command_long(9, rca)) return false;
    size = csd_blocks();
    if (!size) return fail(E_SIZE);
    writable = csd_bits(13, 12) == 0;
    if (!command(7, rca) || !wait_ready()) return false;
    if (!command(55, rca) || !command(6, 2)) return false;      // four data lines
    if (!high_capacity && !command(16, 512)) return false;
    sdio_fast(true);
    if (!command(13, rca)) return false;
    if (ST_STATE(status) != STATE_TRAN) return fail(E_START);
    blocks = size;
    return true;
}

// ---- Transfers ----

// CRC16 of the four data lines at once, their bits side by side: crc[0] and
// crc[1] are the 16 nibbles as they go on the bus
static void crc16x4(const uint32_t *data, uint32_t crc[2])
{
    uint64_t c = 0;
    for (unsigned i = 0; i < SDIO_BLOCK_WORDS; i++) {
        uint32_t x = (uint32_t)(c >> 32) ^ __builtin_bswap32(data[i]);
        x ^= x >> 16;
        c = c << 32 ^ (uint64_t)x << 48 ^ (uint64_t)x << 20 ^ x;
    }
    crc[0] = (uint32_t)(c >> 32);
    crc[1] = (uint32_t)c;
}

static uint32_t address(uint32_t block) { return high_capacity ? block : block * 512; }

static bool read_once(uint32_t block, uint32_t *data, uint32_t count)
{
    const uint8_t idx = count > 1 ? 18 : 17;
    uint32_t want[2], got[2];
    bool ok = true;

    if (!sdio_read_command(idx, address(block), resp)) return fail(E_COMMAND);
    if (!good_r1(idx, 0)) {             // it may be sending all the same
        sdio_abort();
        stop_transfer(0);
        return false;
    }
    for (uint32_t i = 0; i < count && ok; i++, data += SDIO_BLOCK_WORDS) {
        if (i) sdio_read_more();
        if (!sdio_read_block(data, got, READ_US)) ok = fail(E_READ_TIMEOUT);
        else {
            crc16x4(data, want);
            if (got[0] != want[0] || got[1] != want[1]) ok = fail(E_READ_CRC);
        }
    }
    // After the card's last block it may already have tried the one after
    if ((count > 1 || !ok) && !stop_transfer(ST_OUT_OF_RANGE)) ok = false;
    return ok;
}

static bool write_once(uint32_t block, const uint32_t *data, uint32_t count)
{
    uint32_t crc[2];
    bool ok = true;

    if (!command(count > 1 ? 25 : 24, address(block))) return false;
    for (uint32_t i = 0; i < count && ok; i++, data += SDIO_BLOCK_WORDS) {
        crc16x4(data, crc);
        if (sdio_write_block(data, crc) != 2) ok = fail(E_WRITE_REFUSED);
        if (!wait_ready()) ok = false;
    }
    if ((count > 1 || !ok) && !stop_transfer(0)) ok = false;
    // Whether it was all really written shows in the next status
    if (ok && (!command(13, rca) || ST_STATE(status) != STATE_TRAN)) ok = false;
    return ok;
}

static bool transfer(bool write, uint32_t block, uint8_t *data, uint32_t count)
{
    uint32_t *words = (uint32_t *)(void *)data;

    if (!blocks || count > blocks || block > blocks - count) return false;
    for (int tries = 0; tries < 3; tries++) {
        if (tries && hw_card_wanted()) return false;
        // The last try starts the card again; it must still be the same size
        if (tries == 2) {
            uint32_t size = blocks;
            if (!sd_start() || blocks != size) {
                blocks = 0;
                return false;
            }
        }
        if (write ? write_once(block, words, count) : read_once(block, words, count)) return true;
    }
    return false;
}

bool sd_read(uint32_t block, uint8_t *data, uint32_t count)
{
    return transfer(false, block, data, count);
}

bool sd_write(uint32_t block, const uint8_t *data, uint32_t count)
{
    return transfer(true, block, (uint8_t *)(uintptr_t)data, count);
}

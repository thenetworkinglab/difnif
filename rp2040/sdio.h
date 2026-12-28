// DifNif USB chip: the SD card's bus (RP2040 PIO and DMA)
//
// Copyright (c) 2026 thenetworkinglab
// SPDX-License-Identifier: CERN-OHL-S-2.0 OR GPL-2.0-or-later
#ifndef SDIO_H
#define SDIO_H

#include <stdbool.h>
#include <stdint.h>

#define PIN_SD_CLK  16
#define PIN_SD_CMD  17
#define PIN_SD_D0   18      // to 21

#define SDIO_BLOCK_WORDS 128u

enum sdio_resp { RESP_NONE = 0, RESP_48 = 6, RESP_136 = 17 };   // length in bytes

void sdio_open(void);               // take the pins: clock low, the rest let go
void sdio_close(void);              // all pins back to inputs
void sdio_abort(void);              // stop whatever is going on
void sdio_fast(bool fast);          // under 400 kHz for start-up, or full speed
void sdio_clocks(unsigned n);       // n clocks, rounded up to a multiple of 32
bool sdio_dat0(void);               // DAT0 is high: the card isn't busy

// Sends a command; the response's bytes go in "resp". False: no response
bool sdio_command(uint8_t idx, uint32_t arg, enum sdio_resp kind, uint8_t *resp);

// Reads: the command, then for each block sdio_read_block, with
// sdio_read_more before each one after the first. False: timed out
bool sdio_read_command(uint8_t idx, uint32_t arg, uint8_t *resp);
bool sdio_read_block(uint32_t *data, uint32_t crc[2], uint32_t timeout_us);
void sdio_read_more(void);

// Writes one block; the card's answer (2 = accepted, 5 = bad CRC, or -1)
int sdio_write_block(const uint32_t *data, const uint32_t crc[2]);

#endif

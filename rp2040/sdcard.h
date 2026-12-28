// DifNif USB chip: the SD card
//
// Copyright (c) 2026 thenetworkinglab
// SPDX-License-Identifier: CERN-OHL-S-2.0 OR GPL-2.0-or-later
#ifndef SDCARD_H
#define SDCARD_H

#include <stdbool.h>
#include <stdint.h>

void sd_attach(void);               // take the bus's pins, before the switch moves to us
void sd_detach(void);               // let go of them, after it has moved away
bool sd_start(void);                // from any state the card may be in
bool sd_alive(void);                // it answers, and is ready for a transfer
void sd_finish(void);               // wait for it to finish what it's doing
void sd_forget(void);               // it has gone: sd_start needed
uint32_t sd_blocks(void);           // its size in 512-byte blocks, 0 = no card
bool sd_writable(void);
unsigned sd_error(void);            // what went wrong last (sdcard.c)

// "data" must be on a 4-byte boundary. Errors are retried, twice, unless
// hw_card_wanted() says there's no time for that
bool sd_read(uint32_t block, uint8_t *data, uint32_t count);
bool sd_write(uint32_t block, const uint8_t *data, uint32_t count);

bool hw_card_wanted(void);          // the PS/2 is on and needs the card back

#endif

// DifNif USB chip: FPGA image loader (hardware-independent part)
//
// Takes the 512-byte sectors a computer writes to the USB drive, picks out
// the UF2 blocks of an FPGA image, and writes them to the FPGA's
// configuration flash, reading every page back.
//
// Copyright (c) 2026 thenetworkinglab
// SPDX-License-Identifier: CERN-OHL-S-2.0 OR GPL-2.0-or-later
#ifndef LOADER_H
#define LOADER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define UF2_FAMILY_DIFNIF 0xD1F41CE4u   // as in tools/bin2uf2.py
#define FPGA_FLASH_SIZE   (1024u * 1024u)
#define FLASH_PAGE        256u
#define FLASH_SECTOR      4096u
#define UF2_MAX_BLOCKS    (FPGA_FLASH_SIZE / FLASH_PAGE)

enum loader_state {
    LD_IDLE,        // nothing loaded since start-up
    LD_LOADING,     // the FPGA is held in reset, the flash being written
    LD_STARTING,    // all written; waiting for the FPGA to start
    LD_OK,          // written, checked, and the FPGA is running
    LD_FAILED,      // see loader_message()
};

// Provided by the hardware (main.c) or the test (test/test_loader.c)
bool hw_board_powered(void);                // the board's 3.3 V is there
void hw_flash_take(void);                   // FPGA into reset, drive the SPI pins
void hw_flash_release(void);                // SPI pins back to inputs, FPGA out of reset
void hw_flash_cs(bool active);
void hw_flash_xfer(const uint8_t *tx, uint8_t *rx, size_t n);  // either may be NULL
bool hw_fpga_running(void);                 // CDONE is high
uint32_t hw_ms(void);
void hw_wait_us(uint32_t us);

void loader_sector(const uint8_t *data);    // each 512 bytes written to the drive
void loader_poll(void);                     // call often: timeouts and the FPGA's start
enum loader_state loader_state(void);
const char *loader_message(void);           // the last result, one line of plain text
unsigned loader_changes(void);              // goes up when a load finishes or fails

#endif

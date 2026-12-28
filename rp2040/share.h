// DifNif USB chip: who has the SD card, the FPGA or USB
//
// Copyright (c) 2026 thenetworkinglab
// SPDX-License-Identifier: CERN-OHL-S-2.0 OR GPL-2.0-or-later
#ifndef SHARE_H
#define SHARE_H

#include <stdbool.h>
#include <stdint.h>

// Provided by main.c
uint32_t hw_ps2_mv(void);           // the PS/2's +5 V, in millivolts
bool hw_usb_ready(void);            // connected to a computer that has set us up
bool hw_sd_released(void);          // sd_rel: the FPGA has let go of the card
void hw_sd_ask(bool ask);           // sd_req
void hw_sd_switch(bool to_usb);     // the bus switches
void hw_power_failing(bool failing);    // pfail

void share_poll(void);              // call often
bool share_card_ready(void);        // USB may use the card
void share_eject(void);             // the computer has finished with it
const char *share_news(void);       // something to put in the log, or NULL

#endif

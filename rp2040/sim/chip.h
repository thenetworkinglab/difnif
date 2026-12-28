// The simulated RP2040, as host.c sees it
//
// Copyright (c) 2026 thenetworkinglab
// SPDX-License-Identifier: CERN-OHL-S-2.0 OR GPL-2.0-or-later
#ifndef CHIP_H
#define CHIP_H

#include <stdbool.h>
#include <stdint.h>

void sim_error(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void sim_log(const char *line);              // a line from the USB serial port
void host_sleep_us(unsigned us);            // host.c's thread only
void host_main(void);                       // the computer at the other end of the USB cable

enum { OP_NONE, OP_PLUG, OP_UNPLUG, OP_READY, OP_CAPACITY, OP_READ, OP_WRITE, OP_EJECT, OP_KEY };
extern volatile int host_op, host_lun, host_result, host_sense;
extern volatile uint32_t host_lba, host_count;
extern uint8_t host_buf[1 << 18];

#endif

// TinyUSB configuration: one serial port, one drive
//
// Copyright (c) 2026 thenetworkinglab
// SPDX-License-Identifier: CERN-OHL-S-2.0 OR GPL-2.0-or-later
#ifndef TUSB_CONFIG_H
#define TUSB_CONFIG_H

#define CFG_TUSB_RHPORT0_MODE   OPT_MODE_DEVICE
#define CFG_TUD_ENDPOINT0_SIZE  64

#define CFG_TUD_CDC             1
#define CFG_TUD_MSC             1
#define CFG_TUD_HID             0
#define CFG_TUD_MIDI            0
#define CFG_TUD_VENDOR          0

#define CFG_TUD_CDC_RX_BUFSIZE  256
#define CFG_TUD_CDC_TX_BUFSIZE  2048
#define CFG_TUD_MSC_EP_BUFSIZE  16384   // SD cards write many blocks at once far faster

#endif

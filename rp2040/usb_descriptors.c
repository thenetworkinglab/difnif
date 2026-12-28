// DifNif USB chip: USB descriptors (serial port + drive)
//
// Copyright (c) 2026 thenetworkinglab
// SPDX-License-Identifier: CERN-OHL-S-2.0 OR GPL-2.0-or-later

#include <string.h>

#include "pico/unique_id.h"
#include "tusb.h"

// pid.codes' test ID: for our own bench only. Get a real one before boards
// or this firmware go to anyone else.
#define USB_VID 0x1209
#define USB_PID 0x0001

enum { ITF_CDC, ITF_CDC_DATA, ITF_MSC, ITF_TOTAL };
enum { EP_CDC_NOTIFY = 0x81, EP_CDC_OUT = 0x02, EP_CDC_IN = 0x82, EP_MSC_OUT = 0x03, EP_MSC_IN = 0x83 };
enum { STR_LANG, STR_MAKER, STR_PRODUCT, STR_SERIAL, STR_CDC, STR_MSC };

static const tusb_desc_device_t device = {
    .bLength = sizeof(tusb_desc_device_t),
    .bDescriptorType = TUSB_DESC_DEVICE,
    .bcdUSB = 0x0200,
    .bDeviceClass = TUSB_CLASS_MISC,
    .bDeviceSubClass = MISC_SUBCLASS_COMMON,
    .bDeviceProtocol = MISC_PROTOCOL_IAD,
    .bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE,
    .idVendor = USB_VID,
    .idProduct = USB_PID,
    .bcdDevice = 0x0001,
    .iManufacturer = STR_MAKER,
    .iProduct = STR_PRODUCT,
    .iSerialNumber = STR_SERIAL,
    .bNumConfigurations = 1,
};

#define CONFIG_LEN (TUD_CONFIG_DESC_LEN + TUD_CDC_DESC_LEN + TUD_MSC_DESC_LEN)

static const uint8_t config[] = {
    TUD_CONFIG_DESCRIPTOR(1, ITF_TOTAL, 0, CONFIG_LEN, 0, 500),
    TUD_CDC_DESCRIPTOR(ITF_CDC, STR_CDC, EP_CDC_NOTIFY, 8, EP_CDC_OUT, EP_CDC_IN, 64),
    TUD_MSC_DESCRIPTOR(ITF_MSC, STR_MSC, EP_MSC_OUT, EP_MSC_IN, 64),
};

uint8_t const *tud_descriptor_device_cb(void) { return (uint8_t const *)&device; }

uint8_t const *tud_descriptor_configuration_cb(uint8_t index)
{
    (void)index;
    return config;
}

uint16_t const *tud_descriptor_string_cb(uint8_t index, uint16_t langid)
{
    static uint16_t out[33];
    static char serial[2 * PICO_UNIQUE_BOARD_ID_SIZE_BYTES + 1];
    const char *s;
    size_t n;

    (void)langid;
    switch (index) {
    case STR_LANG:
        out[0] = (uint16_t)(TUSB_DESC_STRING << 8 | 4);
        out[1] = 0x0409;
        return out;
    case STR_MAKER:   s = "thenetworkinglab"; break;
    case STR_PRODUCT: s = "DifNif"; break;
    case STR_SERIAL:
        pico_get_unique_board_id_string(serial, sizeof serial);
        s = serial;
        break;
    case STR_CDC:     s = "DifNif serial"; break;
    case STR_MSC:     s = "DifNif drive"; break;
    default:          return NULL;
    }
    n = strlen(s);
    if (n > 32) n = 32;
    for (size_t i = 0; i < n; i++) out[1 + i] = (uint8_t)s[i];
    out[0] = (uint16_t)(TUSB_DESC_STRING << 8 | (2 * n + 2));
    return out;
}

// DifNif USB chip: who has the SD card, the FPGA or USB
//
// The FPGA has it by default. USB gets it only when the PS/2 is off and a
// computer is connected, and only once the FPGA has let go; the FPGA gets it
// back as soon as the PS/2 comes on, the computer ejects it, or the USB
// cable goes. The FPGA's side is card_handover() in fw/esdi.c.
//
// Copyright (c) 2026 thenetworkinglab
// SPDX-License-Identifier: CERN-OHL-S-2.0 OR GPL-2.0-or-later

#include "share.h"

#include <stddef.h>

#include "loader.h"
#include "sdcard.h"

// The PS/2's +5 V, in millivolts. In between, nothing changes: it takes a
// few milliseconds to rise, and up to a second to die away
#define MV_ON           2500
#define MV_OFF          1500
#define MV_GOOD         4600        // well up
#define MV_FAILING      4400        // was up, and is on its way down

// Milliseconds. The simulation shortens them
#ifndef SHARE_SPEEDUP
#define SHARE_SPEEDUP   1
#endif
#define T_OFF           (500 / SHARE_SPEEDUP)   // off for this long before we ask
#define T_NO_FPGA       (1000 / SHARE_SPEEDUP)  // an FPGA that isn't running won't answer
#define T_SLOW          (3000 / SHARE_SPEEDUP)  // say so if a running one doesn't
#define T_RETRY         (2000 / SHARE_SPEEDUP)  // between tries at starting a card
#define T_CHECK         (1000 / SHARE_SPEEDUP)  // between checks that it's still there

static enum { WITH_FPGA, ASKING, WITH_USB } who;
static bool ps2_on = true;          // until we know better
static bool failing, was_good, ejected, said_slow, said_no_card;
static uint32_t t_not_off, t_asked, t_card;
static const char *news;

const char *share_news(void)
{
    const char *n = news;
    news = NULL;
    return n;
}

static void watch_power(uint32_t now)
{
    uint32_t mv = hw_ps2_mv();

    if (mv > MV_OFF) t_not_off = now;
    if (mv > MV_ON) ps2_on = true;
    else if (now - t_not_off >= T_OFF) ps2_on = false;

    if (mv >= MV_GOOD) {
        was_good = true;
        failing = false;
    } else if (was_good && mv < MV_FAILING) {
        failing = true;
    }
    if (!ps2_on) was_good = failing = false;
    hw_power_failing(failing);
}

// For sdcard.c, which may be a while over a card with errors
bool hw_card_wanted(void)
{
    watch_power(hw_ms());
    return ps2_on;
}

static void take(uint32_t now)
{
    sd_attach();                        // our side is ready before the switch moves
    hw_sd_switch(true);
    who = WITH_USB;
    said_no_card = false;
    t_card = now - T_RETRY;             // start it straight away
    news = "SD card: USB has it";
}

static void give_back(void)
{
    if (who == WITH_USB) {
        sd_finish();
        hw_sd_switch(false);
        sd_detach();
        news = "SD card: the FPGA has it";
    }
    hw_sd_ask(false);
    who = WITH_FPGA;
}

void share_poll(void)
{
    uint32_t now = hw_ms();
    bool usb = hw_usb_ready();

    watch_power(now);
    if (!usb) ejected = false;          // plugging it in again brings the card back

    if (ps2_on || !usb || ejected) {
        if (who != WITH_FPGA) give_back();
        return;
    }
    switch (who) {
    case WITH_FPGA:
        // Not until it has seen the last request end
        if (hw_fpga_running() && hw_sd_released()) break;
        hw_sd_ask(true);
        t_asked = now;
        said_slow = false;
        who = ASKING;
        break;
    case ASKING:
        if (hw_fpga_running() ? hw_sd_released() : now - t_asked >= T_NO_FPGA) {
            take(now);
        } else if (!said_slow && now - t_asked >= T_SLOW) {
            said_slow = true;
            news = "SD card: waiting for the FPGA to let go of it";
        }
        break;
    case WITH_USB:
        if (!sd_blocks()) {
            if (now - t_card < T_RETRY) break;
            if (sd_start()) {
                news = "SD card: ready";
                said_no_card = false;
            } else if (!said_no_card) {
                news = "SD card: none, or it doesn't answer";
                said_no_card = true;
            }
            t_card = hw_ms();
        } else if (now - t_card >= T_CHECK) {
            if (!sd_alive() && !sd_alive()) {
                sd_forget();
                news = "SD card: gone";
            }
            t_card = now;
        }
        break;
    }
}

bool share_card_ready(void) { return who == WITH_USB && !ps2_on && sd_blocks(); }
void share_eject(void) { ejected = true; }

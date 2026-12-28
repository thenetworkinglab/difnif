// The computer at the other end of the USB cable, for the simulated USB chip
//
// The firmware's own copy of TinyUSB runs on top of a pretend USB
// controller. This drives it as a computer would: it plugs in, sets the
// device up, opens the serial port and sends the drives SCSI commands, with
// the requests, stalls and status blocks of the real thing, but not the
// signals on the wires or their timing (transfers here are faster).
//
// Copyright (c) 2026 thenetworkinglab
// SPDX-License-Identifier: CERN-OHL-S-2.0 OR GPL-2.0-or-later

#include <stdio.h>
#include <string.h>

#include "tusb.h"
#include "device/dcd.h"

#include "chip.h"

// ---- The pretend controller ----

static struct { uint8_t *buf; unsigned len; volatile bool armed, stalled, open; } ep[16][2];
static bool pulled_up, configured;

static unsigned num(uint8_t a) { return a & 15; }
static unsigned dir(uint8_t a) { return a >> 7; }

bool dcd_init(uint8_t r, const tusb_rhport_init_t *i) { (void)r; (void)i; pulled_up = true; return true; }
void dcd_int_enable(uint8_t r) { (void)r; }
void dcd_int_disable(uint8_t r) { (void)r; }
void dcd_int_handler(uint8_t r) { (void)r; }
void dcd_set_address(uint8_t r, uint8_t a) { (void)a; dcd_edpt_xfer(r, 0x80, NULL, 0); }
void dcd_remote_wakeup(uint8_t r) { (void)r; }
void dcd_connect(uint8_t r) { (void)r; pulled_up = true; }
void dcd_disconnect(uint8_t r) { (void)r; pulled_up = false; }
void dcd_sof_enable(uint8_t r, bool on) { (void)r; (void)on; }
bool dcd_edpt_open(uint8_t r, tusb_desc_endpoint_t const *d)
{
    (void)r;
    ep[num(d->bEndpointAddress)][dir(d->bEndpointAddress)].open = true;
    return true;
}
void dcd_edpt_close_all(uint8_t r) { (void)r; memset(&ep[1], 0, sizeof ep - sizeof ep[0]); }
bool dcd_edpt_xfer(uint8_t r, uint8_t a, uint8_t *buf, uint16_t n)
{
    (void)r;
    if (ep[num(a)][dir(a)].armed) sim_error("USB: endpoint %02X used twice at once", a);
    ep[num(a)][dir(a)].buf = buf;
    ep[num(a)][dir(a)].len = n;
    ep[num(a)][dir(a)].armed = true;
    return true;
}
void dcd_edpt_close(uint8_t r, uint8_t a) { (void)r; ep[num(a)][dir(a)].open = false; }
void dcd_edpt_stall(uint8_t r, uint8_t a) { (void)r; ep[num(a)][dir(a)].stalled = true; ep[num(a)][dir(a)].armed = false; }
void dcd_edpt_clear_stall(uint8_t r, uint8_t a) { (void)r; ep[num(a)][dir(a)].stalled = false; }

// ---- Transfers ----

enum { DONE = 0, STALLED = -1, TIMED_OUT = -2, GONE = -3 };

static int wait_armed(uint8_t a, unsigned ms)
{
    for (unsigned t = 0; t < ms * 200; t++) {
        if (!pulled_up) return GONE;
        if (ep[num(a)][dir(a)].stalled) return STALLED;
        if (ep[num(a)][dir(a)].armed) return DONE;
        host_sleep_us(5);
    }
    return TIMED_OUT;
}

static void finish(uint8_t a, unsigned n)
{
    ep[num(a)][dir(a)].armed = false;
    dcd_event_xfer_complete(0, a, n, XFER_RESULT_SUCCESS, true);
}

// Bytes received, or an error
static int usb_in(uint8_t a, void *to, unsigned want, unsigned ms)
{
    unsigned got = 0;
    for (;;) {
        int r = wait_armed(a, ms);
        if (r) return got && r == STALLED ? (int)got : r;
        unsigned n = ep[num(a)][1].len;
        if (got + n > want) { sim_error("USB: endpoint %02X sent %u bytes, %u expected", a, got + n, want); return TIMED_OUT; }
        if (n) memcpy((uint8_t *)to + got, ep[num(a)][1].buf, n);
        host_sleep_us(1 + n / 128);
        finish(a, n);
        got += n;
        if (got == want || n % 64 || !n) return (int)got;
    }
}

static int usb_out(uint8_t a, const void *from, unsigned n, unsigned ms)
{
    unsigned sent = 0;
    while (sent < n) {
        int r = wait_armed(a, ms);
        if (r) return r;
        unsigned part = ep[num(a)][0].len < n - sent ? ep[num(a)][0].len : n - sent;
        host_sleep_us(1 + part / 128);
        memcpy(ep[num(a)][0].buf, (const uint8_t *)from + sent, part);
        finish(a, part);
        sent += part;
    }
    return DONE;
}

static int control(uint8_t type, uint8_t req, uint16_t value, uint16_t index, uint16_t len, void *data)
{
    uint8_t s[8] = { type, req, (uint8_t)value, (uint8_t)(value >> 8), (uint8_t)index,
                     (uint8_t)(index >> 8), (uint8_t)len, (uint8_t)(len >> 8) };
    uint8_t none[64];
    int r;

    ep[0][0].armed = ep[0][1].armed = ep[0][0].stalled = ep[0][1].stalled = false;
    dcd_event_setup_received(0, s, true);
    if (type & 0x80) {
        r = usb_in(0x80, data, len, 50);
        if (r < 0) return r;
        int st = wait_armed(0x00, 50);
        if (st) return st;
        finish(0x00, 0);
        return r;
    }
    if (len) {
        r = usb_out(0x00, data, len, 50);
        if (r) return r;
    }
    return usb_in(0x80, none, 0, 50);
}

// ---- The drives ----

#define EP_OUT 0x03
#define EP_IN  0x83

static uint32_t tag;

// SCSI command status: 0 good, 1 failed, 2 out of step; or an error above
static int scsi(int lun, const uint8_t *cmd, unsigned cmd_len, bool in, void *data, unsigned len, unsigned ms)
{
    uint8_t cbw[31] = { 'U', 'S', 'B', 'C' }, csw[13];
    int r;

    tag++;
    memcpy(cbw + 4, &tag, 4);
    memcpy(cbw + 8, &len, 4);
    cbw[12] = in ? 0x80 : 0;
    cbw[13] = (uint8_t)lun;
    cbw[14] = (uint8_t)cmd_len;
    memcpy(cbw + 15, cmd, cmd_len);
    if ((r = usb_out(EP_OUT, cbw, 31, ms))) return r;
    if (len) {
        r = in ? usb_in(EP_IN, data, len, ms) : usb_out(EP_OUT, data, len, ms);
        if (r == STALLED || (in && r >= 0 && r < (int)len && ep[3][1].stalled)) {
            if (control(0x02, 1, 0, in ? EP_IN : EP_OUT, 0, NULL) < 0) return TIMED_OUT;    // clear the halt
        } else if (r < 0) {
            return r;
        }
    }
    r = usb_in(EP_IN, csw, 13, ms);
    if (r == STALLED) {
        if (control(0x02, 1, 0, EP_IN, 0, NULL) < 0) return TIMED_OUT;
        r = usb_in(EP_IN, csw, 13, ms);
    }
    if (r != 13) return r < 0 ? r : TIMED_OUT;
    if (memcmp(csw, "USBS", 4) || memcmp(csw + 4, &tag, 4)) { sim_error("USB: bad status block"); return TIMED_OUT; }
    return csw[12];
}

// As a computer does: after a failure, ask why. host_sense = key << 8 | code
static int scsi_ask(int lun, const uint8_t *cmd, unsigned cmd_len, bool in, void *data, unsigned len, unsigned ms)
{
    static const uint8_t request_sense[6] = { 0x03, 0, 0, 0, 18, 0 };
    uint8_t why[18] = { 0 };
    int r = scsi(lun, cmd, cmd_len, in, data, len, ms);
    host_sense = 0;
    if (r == 1 && scsi(lun, request_sense, 6, true, why, 18, ms) == 0) host_sense = why[2] << 8 | why[12];
    return r;
}

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

static int rdwr(bool write, int lun, uint32_t lba, uint32_t n)
{
    uint8_t c[10] = { write ? 0x2A : 0x28, 0, (uint8_t)(lba >> 24), (uint8_t)(lba >> 16), (uint8_t)(lba >> 8),
                      (uint8_t)lba, 0, (uint8_t)(n >> 8), (uint8_t)n, 0 };
    return scsi_ask(lun, c, 10, !write, host_buf, n * 512, 5000);
}

static int plug_in(void)
{
    uint8_t d[256];
    int n;

    for (int t = 0; !pulled_up; t++) {
        if (t == 2000) return GONE;
        host_sleep_us(50);
    }
    memset(ep, 0, sizeof ep);
    dcd_event_bus_reset(0, TUSB_SPEED_FULL, true);
    host_sleep_us(100);
    if (control(0x80, 6, 0x0100, 0, 18, d) != 18 || d[8] != 0x09 || d[9] != 0x12) return -10;
    if (control(0x00, 5, 7, 0, 0, NULL) < 0) return -11;
    if (control(0x80, 6, 0x0200, 0, 9, d) != 9) return -12;
    n = d[2] | d[3] << 8;
    if (control(0x80, 6, 0x0200, 0, (uint16_t)n, d) != n) return -13;
    for (uint8_t i = 1; i <= 5; i++) if (control(0x80, 6, 0x0300 | i, 0x0409, 255, d) < 4) return -14;
    if (control(0x00, 9, 1, 0, 0, NULL) < 0) return -15;
    if (control(0xA1, 0xFE, 0, 2, 1, d) != 1) return -16;       // how many drives, less one
    n = d[0];
    if (control(0x21, 0x22, 3, 0, 0, NULL) < 0) return -17;     // open the serial port
    for (int lun = 0; lun <= n; lun++) {
        static const uint8_t inquiry[6] = { 0x12, 0, 0, 0, 36, 0 };
        if (scsi_ask(lun, inquiry, 6, true, d, 36, 100) || !(d[1] & 0x80)) return -18;
    }
    configured = true;
    return n + 1;
}

static int one_op(int op)
{
    uint8_t d[36];
    uint8_t c[10] = { 0 };

    switch (op) {
    case OP_PLUG: return plug_in();
    case OP_UNPLUG: configured = false; return 0;
    case OP_READY: return scsi_ask(host_lun, c, 6, false, NULL, 0, 5000);
    case OP_CAPACITY: {
        c[0] = 0x25;
        int r = scsi_ask(host_lun, c, 10, true, d, 8, 5000);
        host_count = r ? 0 : be32(d) + 1;
        return r;
    }
    case OP_READ: return rdwr(false, host_lun, host_lba, host_count);
    case OP_WRITE: {
        int r = rdwr(true, host_lun, host_lba, host_count);
        c[0] = 0x35;                                            // synchronize cache, as Macs do
        return r ? r : scsi_ask(host_lun, c, 10, false, NULL, 0, 5000);
    }
    case OP_EJECT:
        c[0] = 0x1B;
        c[4] = 2;
        return scsi_ask(host_lun, c, 6, false, NULL, 0, 5000);
    case OP_KEY: d[0] = (uint8_t)host_lba; return usb_out(0x02, d, 1, 100);
    }
    return -20;
}

// What the serial port says, a line at a time
static void serial_port(void)
{
    static char line[160];
    static unsigned n;
    uint8_t d[64];

    while (configured && ep[2][1].armed && !ep[2][1].stalled) {
        unsigned len = ep[2][1].len;
        if (len > sizeof d) { sim_error("USB: serial packet of %u bytes", len); len = sizeof d; }
        memcpy(d, ep[2][1].buf, len);
        finish(0x82, len);
        for (unsigned i = 0; i < len; i++) {
            if (d[i] == '\n' || n == sizeof line - 1) {
                line[n] = 0;
                if (n) sim_log(line);
                n = 0;
            } else if (d[i] != '\r') {
                line[n++] = (char)d[i];
            }
        }
        host_sleep_us(2);
    }
}

void host_main(void)
{
    for (;;) {
        host_sleep_us(5);
        serial_port();
        if (host_op != OP_NONE) {
            host_result = one_op(host_op);
            host_op = OP_NONE;
        }
    }
}

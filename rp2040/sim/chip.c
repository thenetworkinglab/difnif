// A simulated RP2040, for running the USB chip's own firmware inside a
// Verilog simulation of the rest of the board (a VPI module for vvp).
//
// The firmware's C runs as it is, compiled for this computer, in its own
// thread. That thread and the simulation take strict turns, and every SDK
// call the firmware makes costs it some simulated time. What the firmware
// drives is simulated one 125 MHz clock at a time: the PIO state machines,
// running the instructions pioasm made, with their FIFOs, dividers, delays
// and two-stage input synchronizers; one DMA channel; the GPIO pins and
// their pulls; the ADC; and a UART.
//
// Written from the RP2040 datasheet. The instructions and settings that the
// firmware doesn't use stop the simulation if it ever does.
//
//   $chip_step(in, mv, out, oe, up, down)   once per clock
//   $chip_errors                            things that shouldn't happen
//   $usb_op(op, lun, lba, count)            host.c's computer does something
//   $usb_busy, $usb_result, $usb_sense, $usb_count
//   $usb_get(i), $usb_put(i, v)             its buffer
//   $usb_said("text")                       the serial port has said this
//
// Copyright (c) 2026 thenetworkinglab
// SPDX-License-Identifier: CERN-OHL-S-2.0 OR GPL-2.0-or-later

#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

#include "sdk_sim.h"
#include "chip.h"
#include "vpi_user.h"

#define MHZ 125u

static uint64_t cycle;
static int errors, slow_cpu, seed, no_reassert;
static uint32_t rnd = 1;

static uint32_t rand32(void) { rnd ^= rnd << 13; rnd ^= rnd >> 17; rnd ^= rnd << 5; return rnd; }

void sim_error(const char *fmt, ...)
{
    char s[200];
    va_list a;
    va_start(a, fmt);
    vsnprintf(s, sizeof s, fmt, a);
    va_end(a);
    vpi_printf("%10.3f us  USB chip: %s\n", cycle / (double)MHZ, s);
    errors++;
}

// +usblog shows them; the testbench can look for one with $usb_said("text"),
// which forgets everything up to and including the line it was in
static char said[1 << 16];
static int show_log;

void sim_log(const char *line)
{
    if (show_log) vpi_printf("%10.3f us  serial: %s\n", cycle / (double)MHZ, line);
    size_t n = strlen(said), m = strlen(line);
    if (n + m + 2 > sizeof said) n = 0;
    memcpy(said + n, line, m);
    memcpy(said + n + m, "\n", 2);
}

static void fatal(const char *what)
{
    sim_error("%s", what);
    vpi_flush();
    exit(1);
}

// ---- Threads that take turns with the simulation ----

struct co { pthread_t t; pthread_cond_t c; bool running; uint64_t wake; };
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t sim_turn = PTHREAD_COND_INITIALIZER;
static struct co cpu = { .c = PTHREAD_COND_INITIALIZER }, host = { .c = PTHREAD_COND_INITIALIZER };

static void co_sleep(struct co *me, uint64_t cycles)
{
    me->wake = cycle + (cycles ? cycles : 1);
    me->running = false;
    pthread_cond_signal(&sim_turn);
    while (!me->running) pthread_cond_wait(&me->c, &lock);
}

static void co_run(struct co *c)
{
    c->running = true;
    pthread_cond_signal(&c->c);
    while (c->running) pthread_cond_wait(&sim_turn, &lock);
}

static void *cpu_thread(void *x)
{
    extern int firmware_main(void);
    (void)x;
    pthread_mutex_lock(&lock);
    while (!cpu.running) pthread_cond_wait(&cpu.c, &lock);
    firmware_main();
    fatal("main() returned");
    return NULL;
}

static void *host_thread(void *x)
{
    (void)x;
    pthread_mutex_lock(&lock);
    while (!host.running) pthread_cond_wait(&host.c, &lock);
    host_main();
    return NULL;
}

void host_sleep_us(unsigned us) { co_sleep(&host, (uint64_t)us * MHZ); }

static void (*uart_handler)(void);
static bool irq_on, irq_masked, in_irq, uart_rx_irq;
static bool uart_pending(void);
static unsigned debt;

// The firmware has used some processor time. +slow makes it a slow, uneven
// processor, that's sometimes away for a while
static void spend(unsigned cycles)
{
    debt += cycles;
    if (slow_cpu) {
        debt += rand32() % 200;
        if (rand32() % 400 == 0) debt += rand32() % 5000;
    }
    if (debt >= 40) {
        unsigned d = debt;
        debt = 0;
        co_sleep(&cpu, d);
    }
    if (irq_on && !irq_masked && !in_irq && uart_rx_irq && uart_pending()) {
        in_irq = true;
        uart_handler();
        in_irq = false;
    }
}

// ---- Pins ----

#define PINS 30
static uint32_t pin_in, pin_x;                  // now, and which are X or Z
static uint32_t s1, s2, x1, x2;                 // through the synchronizers
static uint8_t func[PINS];
static uint32_t sio_out, sio_oe, pio_out, pio_oe, up, down = 0x3FFFFFFF;
static bool uart_tx_level = true;

static void out_pins(uint32_t *out, uint32_t *oe)
{
    *out = *oe = 0;
    for (uint p = 0; p < PINS; p++) {
        bool o = false, e = false;
        switch (func[p]) {
        case GPIO_FUNC_SIO:  o = sio_out >> p & 1; e = sio_oe >> p & 1; break;
        case GPIO_FUNC_PIO0: o = pio_out >> p & 1; e = pio_oe >> p & 1; break;
        case GPIO_FUNC_UART: if (p == 4) { o = uart_tx_level; e = true; } break;
        }
        *out |= (uint32_t)o << p;
        *oe |= (uint32_t)e << p;
    }
}

void gpio_init(uint p) { sio_oe &= ~(1u << p); sio_out &= ~(1u << p); func[p] = GPIO_FUNC_SIO; spend(20); }
void gpio_set_function(uint p, enum gpio_function f) { func[p] = (uint8_t)f; spend(6); }
void gpio_set_dir(uint p, bool o) { if (o) sio_oe |= 1u << p; else sio_oe &= ~(1u << p); spend(4); }
void gpio_put(uint p, bool v) { if (v) sio_out |= 1u << p; else sio_out &= ~(1u << p); spend(4); }
void gpio_disable_pulls(uint p) { up &= ~(1u << p); down &= ~(1u << p); spend(4); }
void gpio_pull_up(uint p) { up |= 1u << p; down &= ~(1u << p); spend(4); }
void gpio_pull_down(uint p) { down |= 1u << p; up &= ~(1u << p); spend(4); }
bool gpio_get(uint p)
{
    spend(4);
    if (x2 >> p & 1) sim_error("read GPIO%u while it's undefined", p);
    return s2 >> p & 1;
}

static uint32_t ps2_mv;
static int adc_pin = -1;
void adc_init(void) { spend(100); }
void adc_gpio_init(uint p) { if (p != 26) fatal("ADC: not GPIO26"); down &= ~(1u << p); up &= ~(1u << p); func[p] = GPIO_FUNC_NULL; adc_pin = 0; }
void adc_select_input(uint n) { if (n) fatal("ADC: not input 0"); }
uint16_t adc_read(void)
{
    spend(2 * MHZ);
    if (adc_pin) fatal("ADC: not set up");
    uint32_t v = ps2_mv * 15 / 25 * 4096 / 3300 + rand32() % 25;       // noisy, too
    return (uint16_t)(v < 12 ? 0 : v - 12 > 4095 ? 4095 : v - 12);
}

// ---- PIO ----

struct fifo { uint32_t d[8]; unsigned n, size; };
static struct sm {
    bool on;
    pio_sm_config c;
    uint pc, delay, div;
    uint32_t x, y, isr, osr;
    unsigned isr_n, osr_n;
    bool stalled;
    struct fifo tx, rx;
} sms[4];
static uint16_t imem[32];
static unsigned iused;
pio_hw_t sim_pio0;

static void fifo_put(struct fifo *f, uint32_t v) { f->d[f->n++] = v; }
static uint32_t fifo_get(struct fifo *f)
{
    uint32_t v = f->d[0];
    memmove(f->d, f->d + 1, sizeof f->d - sizeof f->d[0]);
    f->n--;
    return v;
}

static bool pin(uint p, uint n)
{
    if (x2 >> p & 1) sim_error("state machine %u took GPIO%u while it was undefined", n, p);
    return s2 >> p & 1;
}

static void sm_step(uint n, uint32_t *set, uint32_t *val, uint32_t *dset, uint32_t *dval)
{
    struct sm *s = &sms[n];
    uint16_t op = imem[s->pc];
    uint side = s->c.sideset_bits, field = op >> 8 & 31, a = op >> 5 & 7, b = op & 31;
    uint next = s->pc == s->c.wrap ? s->c.wrap_target : s->pc + 1;
    bool stall = false, is_out = op >> 13 == 3;

    if (s->c.sideset_opt || s->c.sideset_pindirs || side > 1) fatal("PIO: side-set setting not modeled");
    // Autopull happens on any cycle that isn't an OUT
    if ((s->delay || !is_out) && s->c.autopull && s->osr_n >= s->c.pull_at && s->tx.n) {
        s->osr = fifo_get(&s->tx);
        s->osr_n = 0;
    }
    if (s->delay) { s->delay--; return; }
    if (side && !(s->stalled && no_reassert)) {
        *set |= 1u << s->c.sideset_base;
        *val = (*val & ~(1u << s->c.sideset_base)) | (field >> 4 & 1) << s->c.sideset_base;
    }
    switch (op >> 13) {
    case 0: {                                   // JMP
        bool go;
        switch (a) {
        case 0: go = true; break;
        case 2: go = s->x != 0; s->x--; break;
        case 6: go = pin(s->c.jmp_pin, n); break;
        default: fatal("PIO: JMP condition not modeled"); return;
        }
        if (go) next = b;
        break;
    }
    case 1: {                                   // WAIT
        uint p;
        if ((a & 3) == 0) p = b;
        else if ((a & 3) == 1) p = (s->c.in_base + b) & 31;
        else { fatal("PIO: WAIT source not modeled"); return; }
        // Seeing a line in the middle of changing is what WAIT is for: either
        // answer will do
        stall = (x2 >> p & 1 ? rand32() & 1 : s2 >> p & 1) != a >> 2;
        break;
    }
    case 2: {                                   // IN
        uint bits = b ? b : 32;
        if (a || s->c.in_right || !s->c.autopush) fatal("PIO: IN not modeled");
        if (s->isr_n + bits >= s->c.push_at && s->rx.n == s->rx.size) { stall = true; break; }
        uint32_t v = 0;
        for (uint i = 0; i < bits; i++) v |= (uint32_t)pin((s->c.in_base + i) & 31, n) << i;
        s->isr = bits == 32 ? v : s->isr << bits | v;
        s->isr_n += bits;
        if (s->isr_n >= s->c.push_at) { fifo_put(&s->rx, s->isr); s->isr = 0; s->isr_n = 0; }
        break;
    }
    case 3: {                                   // OUT
        uint bits = b ? b : 32;
        if (s->c.out_right || !s->c.autopull) fatal("PIO: OUT not modeled");
        if (s->osr_n >= s->c.pull_at) {
            if (s->tx.n) { s->osr = fifo_get(&s->tx); s->osr_n = 0; }
            stall = true;
            break;
        }
        uint32_t v = bits == 32 ? s->osr : s->osr >> (32 - bits);
        s->osr = bits == 32 ? 0 : s->osr << bits;
        s->osr_n += bits;
        uint32_t mask = ((1u << s->c.out_count) - 1) << s->c.out_base;
        switch (a) {
        case 0: *set |= mask; *val = (*val & ~mask) | (v << s->c.out_base & mask); break;
        case 1: s->x = v; break;
        case 3: break;
        case 4: *dset |= mask; *dval = (*dval & ~mask) | (v << s->c.out_base & mask); break;
        default: fatal("PIO: OUT destination not modeled"); return;
        }
        if (s->osr_n >= s->c.pull_at && s->tx.n) { s->osr = fifo_get(&s->tx); s->osr_n = 0; }
        break;
    }
    case 4:                                     // PUSH block
        if (op != (0x8020 | (op & 0x1F00))) fatal("PIO: only PUSH BLOCK is modeled");
        if (s->rx.n == s->rx.size) { stall = true; break; }
        fifo_put(&s->rx, s->isr);
        s->isr = 0;
        s->isr_n = 0;
        break;
    case 5:                                     // NOP (MOV Y, Y)
        if ((op & 0xFF) != 0x42) fatal("PIO: MOV not modeled");
        break;
    default: fatal("PIO: instruction not modeled"); return;
    }
    s->stalled = stall;
    if (stall) return;
    s->pc = next;
    s->delay = field & (31u >> side);
}

pio_sm_config pio_get_default_sm_config(void)
{
    return (pio_sm_config){ .wrap = 31, .out_right = true, .in_right = true, .pull_at = 32, .push_at = 32, .clkdiv = 1 };
}

int pio_add_program(PIO pio, const pio_program_t *p)
{
    uint at = iused;
    (void)pio;
    if (iused + p->length > 32) fatal("PIO: programs don't fit");
    // JMPs are moved to where the program is, as the SDK does
    for (uint i = 0; i < p->length; i++)
        imem[iused++] = (uint16_t)(p->instructions[i] + (p->instructions[i] >> 13 ? 0 : at));
    return (int)at;
}

int pio_sm_init(PIO pio, uint n, uint pc, const pio_sm_config *c)
{
    struct sm *s = &sms[n];
    (void)pio;
    spend(60);
    memset(s, 0, sizeof *s);
    s->c = *c;
    s->pc = pc;
    s->osr_n = 32;
    s->tx.size = c->join == PIO_FIFO_JOIN_TX ? 8 : c->join == PIO_FIFO_JOIN_RX ? 0 : 4;
    s->rx.size = c->join == PIO_FIFO_JOIN_RX ? 8 : c->join == PIO_FIFO_JOIN_TX ? 0 : 4;
    return 0;
}

void pio_sm_set_enabled(PIO pio, uint n, bool on) { (void)pio; sms[n].on = on; spend(6); }
static void must_be_off(uint n) { if (sms[n].on) sim_error("pins changed through state machine %u while it was running", n); }
void pio_sm_set_pins_with_mask(PIO pio, uint n, uint32_t v, uint32_t m) { (void)pio; must_be_off(n); pio_out = (pio_out & ~m) | (v & m); spend(40); }
void pio_sm_set_pindirs_with_mask(PIO pio, uint n, uint32_t v, uint32_t m) { (void)pio; must_be_off(n); pio_oe = (pio_oe & ~m) | (v & m); spend(40); }
void pio_sm_set_consecutive_pindirs(PIO pio, uint n, uint b, uint c, bool out) { uint32_t m = ((1u << c) - 1) << b; pio_sm_set_pindirs_with_mask(pio, n, out ? m : 0, m); }
void pio_gpio_init(PIO pio, uint p) { (void)pio; gpio_set_function(p, GPIO_FUNC_PIO0); }
uint pio_get_dreq(PIO pio, uint n, bool tx) { (void)pio; return n + (tx ? 0 : 4); }

void pio_sm_put_blocking(PIO pio, uint n, uint32_t v)
{
    (void)pio;
    spend(4);
    for (unsigned t = 0; sms[n].tx.n == sms[n].tx.size; t++) {
        spend(5);
        if (t > 10000000) fatal("stuck putting a word in a FIFO");
    }
    fifo_put(&sms[n].tx, v);
}

uint32_t pio_sm_get(PIO pio, uint n)
{
    (void)pio;
    spend(3);
    if (!sms[n].rx.n) fatal("took a word from an empty FIFO");
    return fifo_get(&sms[n].rx);
}

uint32_t pio_sm_get_blocking(PIO pio, uint n)
{
    for (unsigned t = 0; !sms[n].rx.n; t++) {
        spend(5);
        if (t > 1000000) fatal("stuck waiting for a word from a FIFO");
    }
    return pio_sm_get(pio, n);
}

uint pio_sm_get_rx_fifo_level(PIO pio, uint n) { (void)pio; spend(4); return sms[n].rx.n; }
bool pio_sm_is_rx_fifo_empty(PIO pio, uint n) { (void)pio; spend(4); return !sms[n].rx.n; }
bool pio_sm_is_tx_fifo_empty(PIO pio, uint n) { (void)pio; spend(4); return !sms[n].tx.n; }
uint8_t pio_sm_get_pc(PIO pio, uint n) { (void)pio; spend(4); return (uint8_t)sms[n].pc; }

// ---- DMA ----

static struct { bool busy; dma_channel_config c; uint sm; bool in; uint8_t *mem; uint n; } dma;

int dma_claim_unused_channel(bool r) { (void)r; return 0; }
dma_channel_config dma_channel_get_default_config(uint ch) { (void)ch; return (dma_channel_config){ .size = DMA_SIZE_32, .rd_inc = true }; }
bool dma_channel_is_busy(uint ch) { (void)ch; spend(4); return dma.busy; }
void dma_channel_abort(uint ch) { (void)ch; dma.busy = false; spend(10); }
void dma_channel_wait_for_finish_blocking(uint ch)
{
    for (unsigned t = 0; dma_channel_is_busy(ch); t++)
        if (t > 10000000) fatal("stuck waiting for the DMA");
}

void dma_channel_configure(uint ch, const dma_channel_config *c, volatile void *to, const volatile void *from, uint n, bool go)
{
    (void)ch;
    spend(20);
    if (dma.busy) sim_error("DMA started while busy");
    if (c->size != DMA_SIZE_32 || !c->bswap || !go || c->rd_inc == c->wr_inc) fatal("DMA: setting not modeled");
    dma.c = *c;
    dma.in = c->wr_inc;
    dma.sm = c->dreq & 3;
    dma.n = n;
    dma.mem = (uint8_t *)(uintptr_t)(dma.in ? (const volatile void *)to : from);
    if ((uintptr_t)dma.mem & 3) sim_error("DMA buffer isn't on a 4-byte boundary");
    if ((dma.in ? from : (const volatile void *)to) !=
        (dma.in ? &sim_pio0.rxf[dma.sm] : &sim_pio0.txf[dma.sm]) || (c->dreq >= 4) != dma.in)
        fatal("DMA: wrong FIFO or DREQ");
    dma.busy = true;
}

static void dma_step(void)
{
    if (!dma.busy) return;
    struct sm *s = &sms[dma.sm];
    if (dma.in ? !s->rx.n : s->tx.n == s->tx.size) return;
    if (dma.in) {
        uint32_t v = __builtin_bswap32(fifo_get(&s->rx));
        memcpy(dma.mem, &v, 4);
    } else {
        uint32_t v;
        memcpy(&v, dma.mem, 4);
        fifo_put(&s->tx, __builtin_bswap32(v));
    }
    dma.mem += 4;
    if (--dma.n == 0) dma.busy = false;
}

// ---- Time, UART1 (8N1 at 1 Mbaud on GPIO4 and 5), and the rest ----

uint32_t clock_get_hz(enum clock_index c) { (void)c; return MHZ * 1000000; }
uint32_t time_us_32(void) { spend(6); return (uint32_t)(cycle / MHZ); }
absolute_time_t get_absolute_time(void) { spend(10); return cycle / MHZ; }
void busy_wait_us(uint64_t us) { spend((unsigned)us * MHZ + 1); }
void tight_loop_contents(void) { spend(2); }

static struct { uint8_t d[32]; unsigned n; } utx;
static struct { uint32_t d[32]; unsigned n; } urx;
static unsigned tx_t, rx_t, tx_sh, rx_sh, tx_bits, rx_bits;
static uint bit_time;

static void uart_step(void)
{
    if (!bit_time) return;
    if (tx_t) tx_t--;
    else if (tx_bits) {
        uart_tx_level = tx_sh & 1;
        tx_sh >>= 1;
        tx_bits--;
        tx_t = bit_time - 1;
    } else if (utx.n) {
        tx_sh = (unsigned)utx.d[0] << 1 | 0x200;
        memmove(utx.d, utx.d + 1, sizeof utx.d - 1);
        utx.n--;
        tx_bits = 10;
    }
    if (func[5] != GPIO_FUNC_UART) return;
    bool rx = s2 >> 5 & 1;
    if (rx_t) rx_t--;
    else if (!rx_bits) {
        if (!rx) { rx_bits = 10; rx_t = bit_time / 2; rx_sh = 0; }
    } else {
        rx_sh |= (unsigned)rx << (10 - rx_bits);
        rx_t = bit_time - 1;
        if (--rx_bits == 0) {
            uint32_t d = rx_sh >> 1 & 0xFF;
            if (!rx) d |= UART_UARTDR_FE_BITS | (d ? 0 : UART_UARTDR_BE_BITS);
            if (urx.n < 32) urx.d[urx.n++] = d;
            else sim_error("UART overrun: the FPGA's log lost a character");
        }
    }
}

static bool uart_pending(void) { return urx.n; }
uint uart_init(int u, uint baud) { (void)u; bit_time = MHZ * 1000000 / baud; return baud; }
bool uart_is_readable(int u) { (void)u; spend(3); return urx.n; }
bool uart_is_writable(int u) { (void)u; spend(3); return utx.n < 32; }
void uart_putc_raw(int u, char c) { (void)u; spend(4); if (utx.n < 32) utx.d[utx.n++] = (uint8_t)c; }
void uart_set_irq_enables(int u, bool rx, bool tx) { (void)u; uart_rx_irq = rx; if (tx) fatal("UART TX interrupt not modeled"); }
uart_hw_t *uart_get_hw(int u)               // reading dr takes the character
{
    static uart_hw_t hw;
    (void)u;
    spend(3);
    hw.dr = urx.n ? urx.d[0] : 0;
    if (urx.n) { memmove(urx.d, urx.d + 1, sizeof urx.d - 4); urx.n--; }
    return &hw;
}

uint spi_init(int s, uint hz) { (void)s; return hz; }
int spi_write_read_blocking(int s, const uint8_t *t, uint8_t *r, size_t n) { (void)s; (void)t; (void)r; (void)n; fatal("the FPGA's flash was used"); return 0; }
int spi_write_blocking(int s, const uint8_t *t, size_t n) { return spi_write_read_blocking(s, t, NULL, n); }
int spi_read_blocking(int s, uint8_t f, uint8_t *r, size_t n) { (void)f; return spi_write_read_blocking(s, NULL, r, n); }
void irq_set_exclusive_handler(uint i, void (*f)(void)) { if (i != UART1_IRQ) fatal("IRQ not modeled"); uart_handler = f; }
void irq_set_enabled(uint i, bool on) { (void)i; irq_on = on; }
uint32_t save_and_disable_interrupts(void) { uint32_t w = irq_masked; irq_masked = true; return w; }
void restore_interrupts(uint32_t w) { irq_masked = w; }
void reset_usb_boot(uint32_t a, uint32_t b) { (void)a; (void)b; fatal("restarted in the bootloader"); }
void pico_get_unique_board_id_string(char *s, uint n) { snprintf(s, n, "0123456789ABCDEF"); }

// ---- The Verilog side ----

volatile int host_op, host_lun, host_result, host_sense;
volatile uint32_t host_lba, host_count;
uint8_t host_buf[1 << 18];

static vpiHandle args[8];

static int get_args(int want)
{
    vpiHandle call = vpi_handle(vpiSysTfCall, NULL), it = vpi_iterate(vpiArgument, call), h;
    int n = 0;
    while (it && (h = vpi_scan(it)))
        if (n < 8) args[n++] = h;
    if (n != want) fatal("wrong number of arguments to a $usb or $chip task");
    return n;
}

static uint32_t arg_int(int i)
{
    s_vpi_value v = { .format = vpiIntVal };
    vpi_get_value(args[i], &v);
    return (uint32_t)v.value.integer;
}

static void put_int(vpiHandle h, uint32_t x)
{
    s_vpi_value v = { .format = vpiIntVal };
    v.value.integer = (PLI_INT32)x;
    vpi_put_value(h, &v, NULL, vpiNoDelay);
}

static vpiHandle pins[6];

static PLI_INT32 chip_step(PLI_BYTE8 *u)
{
    static uint32_t old[4] = { 1, 1, 1, 1 };
    static uint32_t mv_clock;
    s_vpi_value v;
    (void)u;

    if (!cycle) {
        s_vpi_vlog_info info;
        get_args(6);
        memcpy(pins, args, sizeof pins);
        vpi_get_vlog_info(&info);
        for (int i = 0; i < info.argc; i++) {
            if (!strcmp(info.argv[i], "+slow")) slow_cpu = 1;
            if (!strcmp(info.argv[i], "+noreassert")) no_reassert = 1;
            if (!strcmp(info.argv[i], "+usblog")) show_log = 1;
            if (!strncmp(info.argv[i], "+seed=", 6)) seed = atoi(info.argv[i] + 6);
        }
        rnd = 0x9E3779B9u * (uint32_t)(seed + 1);
        pthread_mutex_lock(&lock);
        pthread_create(&cpu.t, NULL, cpu_thread, NULL);
        pthread_create(&host.t, NULL, host_thread, NULL);
    }
    cycle++;

    v.format = vpiVectorVal;
    vpi_get_value(pins[0], &v);
    s2 = s1; x2 = x1;
    s1 = pin_in; x1 = pin_x;
    pin_in = (uint32_t)v.value.vector[0].aval;
    pin_x = (uint32_t)v.value.vector[0].bval;
    pin_in &= ~pin_x;
    if (mv_clock-- == 0) {
        v.format = vpiIntVal;
        vpi_get_value(pins[1], &v);
        ps2_mv = (uint32_t)v.value.integer;
        mv_clock = 100;
    }

    uint32_t set = 0, val = pio_out, dset = 0, dval = pio_oe;
    for (uint n = 0; n < 4; n++) {              // the highest number wins a pin
        if (!sms[n].on) continue;
        if (sms[n].div) { sms[n].div--; continue; }
        sms[n].div = sms[n].c.clkdiv - 1;
        sm_step(n, &set, &val, &dset, &dval);
    }
    pio_out = val;
    pio_oe = dval;
    dma_step();
    uart_step();
    if (cycle >= cpu.wake) co_run(&cpu);
    if (cycle >= host.wake) co_run(&host);

    uint32_t now[4];
    out_pins(&now[0], &now[1]);
    now[2] = up;
    now[3] = down;
    for (int i = 0; i < 4; i++)
        if (now[i] != old[i]) put_int(pins[2 + i], old[i] = now[i]);
    return 0;
}

static PLI_INT32 usb_op(PLI_BYTE8 *u)
{
    (void)u;
    get_args(4);
    host_lun = (int)arg_int(1);
    host_lba = arg_int(2);
    host_count = arg_int(3);
    host_result = -99;
    host_sense = 0;
    host_op = (int)arg_int(0);
    return 0;
}

static PLI_INT32 usb_put(PLI_BYTE8 *u) { (void)u; get_args(2); host_buf[arg_int(0) % sizeof host_buf] = (uint8_t)arg_int(1); return 0; }

static PLI_INT32 value(PLI_BYTE8 *which)
{
    vpiHandle call = vpi_handle(vpiSysTfCall, NULL);
    uint32_t v = 0;
    switch (which[0]) {
    case 'e': v = (uint32_t)errors; break;
    case 'b': v = host_op != OP_NONE; break;
    case 'r': v = (uint32_t)host_result; break;
    case 's': v = (uint32_t)host_sense; break;
    case 'g': get_args(1); v = host_buf[arg_int(0) % sizeof host_buf]; break;
    case 't': {                                 // $usb_said
        s_vpi_value t = { .format = vpiStringVal };
        get_args(1);
        vpi_get_value(args[0], &t);
        char *at = strstr(said, t.value.str);
        if (at) {
            at = strchr(at, '\n') + 1;
            memmove(said, at, strlen(at) + 1);
            v = 1;
        }
        break;
    }
    case 'c': v = host_count; break;
    }
    put_int(call, v);
    return 0;
}

static void reg(const char *name, bool is_func, PLI_INT32 (*f)(PLI_BYTE8 *), const char *data)
{
    s_vpi_systf_data d = { .type = is_func ? vpiSysFunc : vpiSysTask, .sysfunctype = is_func ? vpiIntFunc : 0,
                           .tfname = (PLI_BYTE8 *)(uintptr_t)name, .calltf = f,
                           .user_data = (PLI_BYTE8 *)(uintptr_t)data };
    vpi_register_systf(&d);
}

static void setup(void)
{
    reg("$chip_step", false, chip_step, "");
    reg("$chip_errors", true, value, "e");
    reg("$usb_op", false, usb_op, "");
    reg("$usb_put", false, usb_put, "");
    reg("$usb_busy", true, value, "b");
    reg("$usb_result", true, value, "r");
    reg("$usb_sense", true, value, "s");
    reg("$usb_get", true, value, "g");
    reg("$usb_count", true, value, "c");
    reg("$usb_said", true, value, "t");
}

void (*vlog_startup_routines[])(void) = { setup, 0 };

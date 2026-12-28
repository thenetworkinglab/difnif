// The parts of the Pico SDK that the USB chip's firmware uses, provided by a
// simulated RP2040 (chip.c) instead of a real one. sim.sh makes a header of
// each SDK name that includes this one, so the firmware compiles unchanged.
//
// Copyright (c) 2026 thenetworkinglab
// SPDX-License-Identifier: CERN-OHL-S-2.0 OR GPL-2.0-or-later
#ifndef SDK_SIM_H
#define SDK_SIM_H

#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

typedef unsigned int uint;

// ---- PIO ----
struct pio_program { const uint16_t *instructions; uint8_t length; int8_t origin; uint8_t pio_version; };
typedef struct pio_program pio_program_t;
enum pio_fifo_join { PIO_FIFO_JOIN_NONE, PIO_FIFO_JOIN_TX, PIO_FIFO_JOIN_RX };
typedef struct {
    uint wrap_target, wrap, sideset_bits, sideset_base, in_base, out_base, out_count, jmp_pin;
    bool sideset_opt, sideset_pindirs, out_right, autopull, in_right, autopush;
    uint pull_at, push_at, clkdiv;
    enum pio_fifo_join join;
} pio_sm_config;
typedef struct { volatile uint32_t txf[4]; volatile uint32_t rxf[4]; } pio_hw_t;
typedef pio_hw_t *PIO;
extern pio_hw_t sim_pio0;
#define pio0 (&sim_pio0)

pio_sm_config pio_get_default_sm_config(void);
static inline void sm_config_set_wrap(pio_sm_config *c, uint t, uint w) { c->wrap_target = t; c->wrap = w; }
static inline void sm_config_set_sideset(pio_sm_config *c, uint n, bool opt, bool dirs) { c->sideset_bits = n; c->sideset_opt = opt; c->sideset_pindirs = dirs; }
static inline void sm_config_set_sideset_pins(pio_sm_config *c, uint b) { c->sideset_base = b; }
static inline void sm_config_set_out_pins(pio_sm_config *c, uint b, uint n) { c->out_base = b; c->out_count = n; }
static inline void sm_config_set_in_pins(pio_sm_config *c, uint b) { c->in_base = b; }
static inline void sm_config_set_jmp_pin(pio_sm_config *c, uint p) { c->jmp_pin = p; }
static inline void sm_config_set_out_shift(pio_sm_config *c, bool right, bool automatic, uint at) { c->out_right = right; c->autopull = automatic; c->pull_at = at; }
static inline void sm_config_set_in_shift(pio_sm_config *c, bool right, bool automatic, uint at) { c->in_right = right; c->autopush = automatic; c->push_at = at; }
static inline void sm_config_set_fifo_join(pio_sm_config *c, enum pio_fifo_join j) { c->join = j; }
static inline void sm_config_set_clkdiv_int_frac(pio_sm_config *c, uint16_t i, uint8_t f) { assert(!f && i); c->clkdiv = i; }
int pio_add_program(PIO pio, const pio_program_t *p);
int pio_sm_init(PIO pio, uint sm, uint pc, const pio_sm_config *c);
void pio_sm_set_enabled(PIO pio, uint sm, bool on);
void pio_sm_set_pins_with_mask(PIO pio, uint sm, uint32_t values, uint32_t mask);
void pio_sm_set_pindirs_with_mask(PIO pio, uint sm, uint32_t dirs, uint32_t mask);
void pio_sm_set_consecutive_pindirs(PIO pio, uint sm, uint base, uint n, bool out);
void pio_sm_put_blocking(PIO pio, uint sm, uint32_t v);
uint32_t pio_sm_get(PIO pio, uint sm);
uint32_t pio_sm_get_blocking(PIO pio, uint sm);
uint pio_sm_get_rx_fifo_level(PIO pio, uint sm);
bool pio_sm_is_rx_fifo_empty(PIO pio, uint sm);
bool pio_sm_is_tx_fifo_empty(PIO pio, uint sm);
uint8_t pio_sm_get_pc(PIO pio, uint sm);
void pio_gpio_init(PIO pio, uint pin);
uint pio_get_dreq(PIO pio, uint sm, bool tx);

// ---- DMA (one channel) ----
enum { DMA_SIZE_8, DMA_SIZE_16, DMA_SIZE_32 };
typedef struct { uint size, dreq; bool bswap, rd_inc, wr_inc; } dma_channel_config;
int dma_claim_unused_channel(bool required);
dma_channel_config dma_channel_get_default_config(uint ch);
static inline void channel_config_set_transfer_data_size(dma_channel_config *c, uint s) { c->size = s; }
static inline void channel_config_set_bswap(dma_channel_config *c, bool b) { c->bswap = b; }
static inline void channel_config_set_read_increment(dma_channel_config *c, bool b) { c->rd_inc = b; }
static inline void channel_config_set_write_increment(dma_channel_config *c, bool b) { c->wr_inc = b; }
static inline void channel_config_set_dreq(dma_channel_config *c, uint d) { c->dreq = d; }
void dma_channel_configure(uint ch, const dma_channel_config *c, volatile void *to, const volatile void *from, uint n, bool go);
bool dma_channel_is_busy(uint ch);
void dma_channel_abort(uint ch);
void dma_channel_wait_for_finish_blocking(uint ch);

// ---- GPIO, ADC ----
enum gpio_function { GPIO_FUNC_NULL, GPIO_FUNC_SPI, GPIO_FUNC_UART, GPIO_FUNC_SIO, GPIO_FUNC_PIO0 };
#define GPIO_IN false
#define GPIO_OUT true
#define PICO_DEFAULT_LED_PIN 25
void gpio_init(uint pin);
void gpio_set_function(uint pin, enum gpio_function f);
void gpio_set_dir(uint pin, bool out);
void gpio_put(uint pin, bool v);
bool gpio_get(uint pin);
void gpio_disable_pulls(uint pin);
void gpio_pull_up(uint pin);
void gpio_pull_down(uint pin);
void adc_init(void);
void adc_gpio_init(uint pin);
void adc_select_input(uint n);
uint16_t adc_read(void);

// ---- Time ----
enum clock_index { clk_sys };
uint32_t clock_get_hz(enum clock_index c);
typedef uint64_t absolute_time_t;
uint32_t time_us_32(void);
void busy_wait_us(uint64_t us);
absolute_time_t get_absolute_time(void);
static inline uint32_t to_ms_since_boot(absolute_time_t t) { return (uint32_t)(t / 1000); }
void tight_loop_contents(void);

// ---- UART1, SPI0 (only to see that it isn't used), interrupts ----
typedef struct { uint32_t dr; } uart_hw_t;
#define uart1 1
#define spi0 0
#define UART1_IRQ 21
#define UART_UARTDR_BE_BITS 0x400u
#define UART_UARTDR_FE_BITS 0x100u
uint uart_init(int u, uint baud);
uart_hw_t *uart_get_hw(int u);
bool uart_is_readable(int u);
bool uart_is_writable(int u);
void uart_putc_raw(int u, char c);
void uart_set_irq_enables(int u, bool rx, bool tx);
uint spi_init(int s, uint hz);
int spi_write_read_blocking(int s, const uint8_t *tx, uint8_t *rx, size_t n);
int spi_write_blocking(int s, const uint8_t *tx, size_t n);
int spi_read_blocking(int s, uint8_t fill, uint8_t *rx, size_t n);
void irq_set_exclusive_handler(uint irq, void (*f)(void));
void irq_set_enabled(uint irq, bool on);
uint32_t save_and_disable_interrupts(void);
void restore_interrupts(uint32_t was);
void reset_usb_boot(uint32_t a, uint32_t b);
#define PICO_UNIQUE_BOARD_ID_SIZE_BYTES 8
void pico_get_unique_board_id_string(char *s, uint n);

#endif

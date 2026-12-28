// DifNif USB chip: the SD card's bus (RP2040 PIO and DMA). See sdio.pio
//
// Copyright (c) 2026 thenetworkinglab
// SPDX-License-Identifier: CERN-OHL-S-2.0 OR GPL-2.0-or-later

#include "sdio.h"

#include "hardware/clocks.h"
#include "hardware/dma.h"
#include "hardware/gpio.h"
#include "hardware/pio.h"
#include "hardware/timer.h"

#include "sdio.pio.h"

#define BUS         pio0
#define PIN_COUNT   6
#define BLOCK_NIBBLES (1024 + 16)       // data and CRC
#define ANSWER_US   2000                // far longer than any answer takes at full speed

_Static_assert(SD_CLK_PIN == PIN_SD_CLK, "sdio.pio has another clock pin");

enum { SM_CMD, SM_RSP, SM_READ, SM_WRITE };
static uint at_cmd, at_rsp, at_read, at_write;      // where the programs are
static uint16_t divider = 1;
static int dma = -1;

// ---- State machines ----

static void start_cmd(void)
{
    pio_sm_config c = sd_cmd_program_get_default_config(at_cmd);
    sm_config_set_sideset_pins(&c, PIN_SD_CLK);
    sm_config_set_out_pins(&c, PIN_SD_CMD, 1);
    sm_config_set_out_shift(&c, false, true, 32);
    sm_config_set_fifo_join(&c, PIO_FIFO_JOIN_TX);
    sm_config_set_clkdiv_int_frac(&c, divider, 0);
    pio_sm_init(BUS, SM_CMD, at_cmd, &c);
}

static void start_rsp(void)
{
    // Always at full speed: it follows the clock pin
    pio_sm_config c = sd_rsp_program_get_default_config(at_rsp);
    sm_config_set_in_pins(&c, PIN_SD_CMD);
    sm_config_set_out_shift(&c, false, true, 32);
    sm_config_set_in_shift(&c, false, true, 32);
    pio_sm_init(BUS, SM_RSP, at_rsp, &c);
}

static void start_read(void)
{
    pio_sm_config c = sd_read_program_get_default_config(at_read);
    sm_config_set_sideset_pins(&c, PIN_SD_CLK);
    sm_config_set_in_pins(&c, PIN_SD_D0);
    sm_config_set_jmp_pin(&c, PIN_SD_D0);
    sm_config_set_out_shift(&c, false, true, 32);
    sm_config_set_in_shift(&c, false, true, 32);
    sm_config_set_clkdiv_int_frac(&c, divider, 0);
    pio_sm_init(BUS, SM_READ, at_read, &c);
}

static void start_write(void)
{
    pio_sm_config c = sd_write_program_get_default_config(at_write);
    sm_config_set_sideset_pins(&c, PIN_SD_CLK);
    sm_config_set_out_pins(&c, PIN_SD_D0, 4);
    sm_config_set_out_shift(&c, false, true, 32);
    sm_config_set_fifo_join(&c, PIO_FIFO_JOIN_TX);
    sm_config_set_clkdiv_int_frac(&c, divider, 0);
    pio_sm_init(BUS, SM_WRITE, at_write, &c);
}

// Let one state machine make the clock. The others have all stopped with it low
static void clock_from(uint sm)
{
    pio_sm_set_enabled(BUS, SM_CMD, sm == SM_CMD);
    pio_sm_set_enabled(BUS, SM_READ, sm == SM_READ);
    pio_sm_set_enabled(BUS, SM_WRITE, sm == SM_WRITE);
}

// Wait until one that sends has sent it all: nothing more to come, and it's
// back at its first instruction, waiting
static void wait_sent(uint sm, uint first)
{
    while (!pio_sm_is_tx_fifo_empty(BUS, sm)) tight_loop_contents();
    while (pio_sm_get_pc(BUS, sm) != first) tight_loop_contents();
}

void sdio_abort(void)
{
    const uint32_t lines = 0x1Fu << PIN_SD_CMD;

    if (dma >= 0) dma_channel_abort((uint)dma);
    for (uint sm = 0; sm < 4; sm++) pio_sm_set_enabled(BUS, sm, false);
    pio_sm_set_pins_with_mask(BUS, SM_CMD, lines, lines | 1u << PIN_SD_CLK);
    pio_sm_set_pindirs_with_mask(BUS, SM_CMD, 1u << PIN_SD_CLK, lines | 1u << PIN_SD_CLK);
    start_cmd();
    start_rsp();
    start_read();
    start_write();
}

// ---- Pins ----

void sdio_open(void)
{
    if (dma < 0) {
        dma = dma_claim_unused_channel(true);
        at_cmd = pio_add_program(BUS, &sd_cmd_program);
        at_rsp = pio_add_program(BUS, &sd_rsp_program);
        at_read = pio_add_program(BUS, &sd_read_program);
        at_write = pio_add_program(BUS, &sd_write_program);
    }
    sdio_abort();
    for (uint pin = PIN_SD_CLK; pin < PIN_SD_CLK + PIN_COUNT; pin++) {
        pio_gpio_init(BUS, pin);
        if (pin == PIN_SD_CLK) gpio_disable_pulls(pin);
        else gpio_pull_up(pin);
    }
    sdio_fast(false);
}

void sdio_close(void)
{
    sdio_abort();
    for (uint pin = PIN_SD_CLK; pin < PIN_SD_CLK + PIN_COUNT; pin++) {
        gpio_set_function(pin, GPIO_FUNC_SIO);
        gpio_set_dir(pin, GPIO_IN);
        if (pin == PIN_SD_CLK) gpio_pull_down(pin);
        else gpio_pull_up(pin);
    }
}

void sdio_fast(bool fast)
{
    divider = fast ? 1 : (uint16_t)(clock_get_hz(clk_sys) / (10 * 380000) + 1);
    sdio_abort();
}

bool sdio_dat0(void) { return gpio_get(PIN_SD_D0); }

// ---- Commands ----

static void send_clocks(unsigned words)
{
    pio_sm_put_blocking(BUS, SM_CMD, (words * 32 - 1) << 1);
    while (words--) pio_sm_put_blocking(BUS, SM_CMD, 0xFFFFFFFFu);
}

void sdio_clocks(unsigned n)
{
    clock_from(SM_CMD);
    send_clocks((n + 31) / 32);
    wait_sent(SM_CMD, at_cmd);
}

static uint8_t crc7(const uint8_t *p, unsigned n)
{
    uint8_t c = 0;
    while (n--) {
        c ^= *p++;
        for (int i = 0; i < 8; i++) c = (uint8_t)(c & 0x80 ? c << 1 ^ 0x12 : c << 1);
    }
    return c;                           // in bits 7-1
}

// 16 clocks with CMD high (the card wants 8 after whatever came before),
// then the command. CMD is let go of before the next clock, for the answer
static void send_command(uint8_t idx, uint32_t arg)
{
    uint8_t b[5] = { (uint8_t)(0x40 | idx), (uint8_t)(arg >> 24), (uint8_t)(arg >> 16),
                     (uint8_t)(arg >> 8), (uint8_t)arg };

    clock_from(SM_CMD);
    pio_sm_put_blocking(BUS, SM_CMD, (64 - 1) << 1 | 1);
    pio_sm_put_blocking(BUS, SM_CMD, 0xFFFF0000u | (uint32_t)b[0] << 8 | b[1]);
    pio_sm_put_blocking(BUS, SM_CMD, arg << 8 | crc7(b, 5) | 1);
    wait_sent(SM_CMD, at_cmd);
    pio_sm_set_enabled(BUS, SM_CMD, false);     // needed to change its pins
    pio_sm_set_consecutive_pindirs(BUS, SM_CMD, PIN_SD_CMD, 1, false);
}

// The clock has stopped just after the command's last bit, so the receiver
// can be started at leisure
static void expect_response(enum sdio_resp kind)
{
    pio_sm_set_enabled(BUS, SM_RSP, false);
    start_rsp();
    pio_sm_put_blocking(BUS, SM_RSP, kind * 8 - 1);
    pio_sm_set_enabled(BUS, SM_RSP, true);
}

// All of a short response; or all but the last byte of a long one, which
// fills the FIFO: that byte waits in the state machine
static bool have_response(enum sdio_resp kind)
{
    return pio_sm_get_rx_fifo_level(BUS, SM_RSP) >= (kind == RESP_136 ? 4u : 2u);
}

// First the whole words, then the last few bytes
static void take_response(enum sdio_resp kind, uint8_t *resp)
{
    unsigned left = kind;
    while (left) {
        uint32_t w = pio_sm_get_blocking(BUS, SM_RSP);
        unsigned n = left < 4 ? left : 4;
        for (unsigned i = n; i-- > 0;) *resp++ = (uint8_t)(w >> 8 * i);
        left -= n;
    }
    pio_sm_set_enabled(BUS, SM_RSP, false);
}

bool sdio_command(uint8_t idx, uint32_t arg, enum sdio_resp kind, uint8_t *resp)
{
    send_command(idx, arg);
    if (kind == RESP_NONE) {
        sdio_clocks(32);
        return true;
    }
    expect_response(kind);
    // It starts within 64 clocks. The clocks left over after it are the 8
    // the card needs
    for (unsigned n = 0; n < 64 + kind * 8u + 64; n += 64) {
        sdio_clocks(64);
        busy_wait_us(1);
        if (have_response(kind)) {
            if (kind == RESP_136) sdio_clocks(32);
            take_response(kind, resp);
            return true;
        }
    }
    sdio_abort();
    return false;
}

// ---- Data ----

static void dma_start(uint sm, bool in, volatile void *data)
{
    dma_channel_config c = dma_channel_get_default_config((uint)dma);
    channel_config_set_transfer_data_size(&c, DMA_SIZE_32);
    channel_config_set_bswap(&c, true);         // the card sends byte 0 first
    channel_config_set_read_increment(&c, !in);
    channel_config_set_write_increment(&c, in);
    channel_config_set_dreq(&c, pio_get_dreq(BUS, sm, !in));
    if (in) dma_channel_configure((uint)dma, &c, data, &BUS->rxf[sm], SDIO_BLOCK_WORDS, true);
    else    dma_channel_configure((uint)dma, &c, &BUS->txf[sm], data, SDIO_BLOCK_WORDS, true);
}

void sdio_read_more(void)
{
    pio_sm_put_blocking(BUS, SM_READ, BLOCK_NIBBLES - 1);
}

// The data can start before the response has ended, so from here the data's
// state machine makes the clock for both
bool sdio_read_command(uint8_t idx, uint32_t arg, uint8_t *resp)
{
    send_command(idx, arg);
    expect_response(RESP_48);
    clock_from(SM_READ);
    sdio_read_more();
    for (uint32_t t0 = time_us_32(); time_us_32() - t0 < ANSWER_US;) {
        if (have_response(RESP_48)) {
            take_response(RESP_48, resp);
            return true;
        }
    }
    sdio_abort();
    return false;
}

bool sdio_read_block(uint32_t *data, uint32_t crc[2], uint32_t timeout_us)
{
    dma_start(SM_READ, true, data);
    for (uint32_t t0 = time_us_32(); dma_channel_is_busy((uint)dma);) {
        if (time_us_32() - t0 > timeout_us) {
            sdio_abort();
            return false;
        }
    }
    crc[0] = pio_sm_get_blocking(BUS, SM_READ);
    crc[1] = pio_sm_get_blocking(BUS, SM_READ);
    return true;
}

int sdio_write_block(const uint32_t *data, const uint32_t crc[2])
{
    int answer = -1;

    // 7 clocks of nothing, the start bits, data, CRC, end bits
    pio_sm_set_enabled(BUS, SM_WRITE, false);   // needed to change its pins
    pio_sm_set_pins_with_mask(BUS, SM_WRITE, 0xFu << PIN_SD_D0, 0xFu << PIN_SD_D0);
    pio_sm_set_consecutive_pindirs(BUS, SM_WRITE, PIN_SD_D0, 4, true);
    clock_from(SM_WRITE);
    pio_sm_put_blocking(BUS, SM_WRITE, 8 + BLOCK_NIBBLES + 1 - 1);
    pio_sm_put_blocking(BUS, SM_WRITE, 0xFFFFFFF0u);
    dma_start(SM_WRITE, false, (volatile void *)(uintptr_t)data);
    dma_channel_wait_for_finish_blocking((uint)dma);
    pio_sm_put_blocking(BUS, SM_WRITE, crc[0]);
    pio_sm_put_blocking(BUS, SM_WRITE, crc[1]);
    pio_sm_put_blocking(BUS, SM_WRITE, 0xFFFFFFFFu);
    wait_sent(SM_WRITE, at_write);
    pio_sm_set_enabled(BUS, SM_WRITE, false);
    pio_sm_set_consecutive_pindirs(BUS, SM_WRITE, PIN_SD_D0, 4, false);

    // The answer on DAT0: a start bit, three bits, and an end bit; then the
    // card is busy
    clock_from(SM_READ);
    pio_sm_put_blocking(BUS, SM_READ, 8 - 1);
    for (uint32_t t0 = time_us_32(); time_us_32() - t0 < ANSWER_US;) {
        if (!pio_sm_is_rx_fifo_empty(BUS, SM_READ)) {
            uint32_t w = pio_sm_get(BUS, SM_READ);
            answer = (int)((w >> 28 & 1) << 2 | (w >> 24 & 1) << 1 | (w >> 20 & 1));
            break;
        }
    }
    if (answer < 0) sdio_abort();
    return answer;
}

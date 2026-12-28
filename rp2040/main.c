// DifNif USB chip firmware
//
// For Rev P3's RP2040, or a Raspberry Pi Pico wired to a Rev P2 board (the
// same GPIOs; docs/rp2040.md has the wiring). Over one USB cable it is:
//
//   * a drive, DIFNIF: copy an FPGA image (a UF2 file from tools/bin2uf2.py)
//     onto it and it's written to the FPGA's configuration flash, checked,
//     and the FPGA restarted. INFO.TXT on the drive says how it went.
//   * a serial port: the processor's log and keys, at 1 Mbaud whatever speed
//     the terminal asks for. Lines starting "[usb]" are this chip's own.
//
// The flash's SPI lines and CRESET are left alone except while an image is
// being written, so the FPGA boots by itself as if this chip weren't there.
//
// Rev P3 only (make BOARD=p3): while the PS/2 is off, the SD card is a second
// drive (share.c), and the FPGA is told when the PS/2's 5 V is failing.
//
// Copyright (c) 2026 thenetworkinglab
// SPDX-License-Identifier: CERN-OHL-S-2.0 OR GPL-2.0-or-later

#include "bsp/board_api.h"
#if DIFNIF_P3
#include "hardware/adc.h"
#endif
#include "hardware/irq.h"
#include "hardware/spi.h"
#include "hardware/sync.h"
#include "hardware/uart.h"
#include "pico/bootrom.h"
#include "pico/stdlib.h"
#include "tusb.h"

#include "drives.h"
#include "loader.h"
#if DIFNIF_P3
#include "share.h"
#endif

#define PIN_CIPO    0       // SPI0, to the FPGA's configuration flash
#define PIN_CS      1
#define PIN_SCK     2
#define PIN_COPI    3
#define PIN_TX      4       // UART1, to the FPGA's processor
#define PIN_RX      5
#define PIN_CRESET  6       // only ever pulled low, never driven high
#define PIN_CDONE   7

// Rev P3 only
#define PIN_SD_REQ  8       // ask the FPGA for the SD card
#define PIN_SD_REL  9       // it has let go
#define PIN_PFAIL   10      // tell it the PS/2's 5 V is failing
#define PIN_SD_SEL  11      // bus switches: low = FPGA (and a pull-down), high = us
#define PIN_VBUS    22      // a computer's 5 V is there (10k/15k divider)
#define PIN_PS2_5V  26      // the PS/2's 5 V (10k/15k divider), ADC input 0

#define SPI_HZ      8000000     // slow enough for jumper wires
#define LOG_BAUD    1000000

// ---- The FPGA and its flash (for loader.c) ----

static void pin_input(uint pin)
{
    gpio_set_function(pin, GPIO_FUNC_SIO);
    gpio_set_dir(pin, GPIO_IN);
    gpio_disable_pulls(pin);
}

// CRESET has a 10k pull-up to the board's 3.3 V, so it reads low against our
// own weak pull-down only if the board is off (or its supervisor is holding
// it, just after power-on)
bool hw_board_powered(void)
{
    gpio_pull_down(PIN_CRESET);
    busy_wait_us(50);
    bool on = gpio_get(PIN_CRESET);
    gpio_disable_pulls(PIN_CRESET);
    return on;
}

static bool uart_on;

static void uart_pin(bool on)
{
    if (on == uart_on) return;
    uart_on = on;
    if (on) gpio_set_function(PIN_TX, GPIO_FUNC_UART);
    else    pin_input(PIN_TX);
}

void hw_flash_take(void)
{
    uart_pin(false);
    gpio_put(PIN_CRESET, 0);
    gpio_set_dir(PIN_CRESET, GPIO_OUT);
    busy_wait_us(100);                  // the FPGA lets go of the SPI lines
    gpio_put(PIN_CS, 1);
    gpio_set_dir(PIN_CS, GPIO_OUT);
    gpio_set_function(PIN_SCK, GPIO_FUNC_SPI);
    gpio_set_function(PIN_COPI, GPIO_FUNC_SPI);
    gpio_set_function(PIN_CIPO, GPIO_FUNC_SPI);
    busy_wait_us(10);
}

void hw_flash_release(void)
{
    pin_input(PIN_SCK);
    pin_input(PIN_COPI);
    pin_input(PIN_CIPO);
    pin_input(PIN_CS);
    busy_wait_us(10);
    gpio_set_dir(PIN_CRESET, GPIO_IN);  // its pull-up starts the FPGA
}

void hw_flash_cs(bool active)
{
    busy_wait_us(1);
    gpio_put(PIN_CS, !active);
    busy_wait_us(1);
}

void hw_flash_xfer(const uint8_t *tx, uint8_t *rx, size_t n)
{
    if (tx && rx)   spi_write_read_blocking(spi0, tx, rx, n);
    else if (tx)    spi_write_blocking(spi0, tx, n);
    else            spi_read_blocking(spi0, 0, rx, n);
}

bool hw_fpga_running(void) { return gpio_get(PIN_CDONE); }
uint32_t hw_ms(void) { return to_ms_since_boot(get_absolute_time()); }
void hw_wait_us(uint32_t us) { busy_wait_us(us); }

// ---- Serial port ----

// What the FPGA sent. When it's full the oldest goes, so a terminal opened
// late still gets the latest part of the log.
#define LOG_SIZE 16384u
static uint8_t log_buf[LOG_SIZE];
static volatile uint32_t log_in, log_out;

static void log_put(uint8_t c)
{
    log_buf[log_in % LOG_SIZE] = c;
    log_in++;
    if (log_in - log_out > LOG_SIZE) log_out = log_in - LOG_SIZE;
}

static void on_uart(void)
{
    while (uart_is_readable(uart1)) {
        uint32_t dr = uart_get_hw(uart1)->dr;
        if (!(dr & (UART_UARTDR_BE_BITS | UART_UARTDR_FE_BITS))) log_put((uint8_t)dr);
    }
}

static void say(const char *text)
{
    uint32_t irq = save_and_disable_interrupts();
    for (const char *p = "\r\n[usb] "; *p; p++) log_put((uint8_t)*p);
    for (const char *p = text; *p; p++) log_put((uint8_t)*p);
    log_put('\r');
    log_put('\n');
    restore_interrupts(irq);
}

static void serial_task(void)
{
    uint8_t buf[64];

    if (tud_cdc_connected()) {
        uint32_t room = tud_cdc_write_available(), n = 0;
        uint32_t irq = save_and_disable_interrupts();
        while (n < sizeof buf && n < room && log_out != log_in)
            buf[n++] = log_buf[log_out++ % LOG_SIZE];
        restore_interrupts(irq);
        if (n) tud_cdc_write(buf, n);
        tud_cdc_write_flush();
    }
    while (tud_cdc_available() && (!uart_on || uart_is_writable(uart1))) {
        uint8_t c;
        tud_cdc_read(&c, 1);
        if (uart_on) uart_putc_raw(uart1, (char)c);     // no FPGA: drop it
    }
}

// Opening the port at 1200 baud restarts the chip in its own bootloader, to
// update this firmware without the BOOTSEL button
void tud_cdc_line_coding_cb(uint8_t itf, cdc_line_coding_t const *lc)
{
    (void)itf;
    if (lc->bit_rate == 1200) reset_usb_boot(0, 0);
}

#if DIFNIF_P3
// ---- Rev P3: the SD card and the two supplies (for share.c) ----

static bool vbus = true;            // TinyUSB starts out connected

uint32_t hw_ps2_mv(void) { return adc_read() * 3300u / 4096 * 25 / 15; }
bool hw_usb_ready(void) { return vbus && tud_mounted(); }
bool hw_sd_released(void) { return gpio_get(PIN_SD_REL); }
void hw_sd_ask(bool ask) { gpio_put(PIN_SD_REQ, ask); }
void hw_sd_switch(bool to_usb) { gpio_put(PIN_SD_SEL, to_usb); }
void hw_power_failing(bool failing) { gpio_put(PIN_PFAIL, failing); }

static void p3_init(void)
{
    static const uint8_t outputs[] = { PIN_SD_REQ, PIN_PFAIL, PIN_SD_SEL };
    for (size_t i = 0; i < sizeof outputs; i++) {
        gpio_init(outputs[i]);              // low
        gpio_set_dir(outputs[i], GPIO_OUT);
    }
    gpio_init(PIN_SD_REL);
    gpio_pull_down(PIN_SD_REL);
    gpio_init(PIN_VBUS);
    gpio_disable_pulls(PIN_VBUS);
    adc_init();
    adc_gpio_init(PIN_PS2_5V);
    adc_select_input(0);
}

// The PS/2 can power us with no computer on the USB cable, or one that's
// off: only connect (which puts 3.3 V on a data line) when its 5 V is there
static void vbus_task(void)
{
    static uint32_t t_same;
    uint32_t now = hw_ms();

    if (gpio_get(PIN_VBUS) == vbus) t_same = now;
    else if (now - t_same >= 20) {
        vbus = !vbus;
        if (vbus) tud_connect();
        else tud_disconnect();
    }
}
#endif

// ---- LED: on = FPGA running, slow blink = not running, fast = loading ----

static void led_task(void)
{
#ifdef PICO_DEFAULT_LED_PIN
    uint32_t now = hw_ms();
    bool on;
    if (loader_state() == LD_LOADING || loader_state() == LD_STARTING) on = now / 60 % 2;
    else if (hw_fpga_running()) on = true;
    else on = now / 500 % 2;
    gpio_put(PICO_DEFAULT_LED_PIN, on);
#endif
}

int main(void)
{
    // First, let go of the lines the FPGA needs to boot: the chip's pins
    // start with weak pull-downs
    static const uint8_t lines[] = { PIN_CIPO, PIN_CS, PIN_SCK, PIN_COPI, PIN_TX, PIN_CRESET, PIN_CDONE };
    for (size_t i = 0; i < sizeof lines; i++) {
        gpio_init(lines[i]);
        gpio_disable_pulls(lines[i]);
    }
    gpio_pull_up(PIN_CDONE);            // Rev P2 has no pull-up of its own

#ifdef PICO_DEFAULT_LED_PIN
    gpio_init(PICO_DEFAULT_LED_PIN);
    gpio_set_dir(PICO_DEFAULT_LED_PIN, GPIO_OUT);
#endif

    spi_init(spi0, SPI_HZ);
    uart_init(uart1, LOG_BAUD);
    gpio_set_function(PIN_RX, GPIO_FUNC_UART);
    gpio_pull_up(PIN_RX);               // idle, not noise, while the FPGA is off
    irq_set_exclusive_handler(UART1_IRQ, on_uart);
    irq_set_enabled(UART1_IRQ, true);
    uart_set_irq_enables(uart1, true, false);

#if DIFNIF_P3
    p3_init();
#endif
    tusb_init();

    unsigned seen = 0;
    bool was_running = false;
    enum loader_state last = LD_IDLE;
    say("DifNif USB chip started");
    while (true) {
        tud_task();
        loader_poll();
        serial_task();
        drives_poll();
        led_task();
#if DIFNIF_P3
        vbus_task();
        share_poll();
        const char *news = share_news();
        if (news) say(news);
#endif

        bool loading = loader_state() == LD_LOADING;
        bool running = !loading && hw_fpga_running();
        uart_pin(running);              // don't drive a pin of an FPGA that's off
        if (running != was_running && !loading) say(running ? "FPGA running" : "FPGA not running");
        if (!loading) was_running = running;
        if (loader_state() != last) {
            last = loader_state();
            if (last == LD_LOADING) say("Loading an FPGA image...");
        }
        if (loader_changes() != seen) {
            seen = loader_changes();
            say(loader_message());
        }
    }
}

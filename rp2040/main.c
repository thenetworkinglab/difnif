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
// Not here yet: the SD card as a drive, and watching the PS/2's 5 V (Rev P3
// only; SD_SEL stays an input, so its pull-down gives the FPGA the card).
//
// This file is part of a fork of DifNif; CERN-OHL-S-2.0.

#include <stdio.h>
#include <string.h>

#include "bsp/board_api.h"
#include "hardware/irq.h"
#include "hardware/spi.h"
#include "hardware/sync.h"
#include "hardware/uart.h"
#include "pico/bootrom.h"
#include "pico/stdlib.h"
#include "tusb.h"

#include "ghostfat.h"
#include "loader.h"

#define PIN_CIPO    0       // SPI0, to the FPGA's configuration flash
#define PIN_CS      1
#define PIN_SCK     2
#define PIN_COPI    3
#define PIN_TX      4       // UART1, to the FPGA's processor
#define PIN_RX      5
#define PIN_CRESET  6       // only ever pulled low, never driven high
#define PIN_CDONE   7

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

// ---- Drive ----

static uint32_t t_write;            // the last write to the drive
static bool drive_out;              // pretending the disk has been taken out
static uint32_t t_out;

static const char *info_text(void)
{
    static char text[1024];
    snprintf(text, sizeof text,
             "DifNif\r\n"
             "======\r\n\r\n"
             "To program the FPGA, copy a .uf2 image onto this drive.\r\n"
             "Make one with tools/bin2uf2.py.\r\n\r\n"
             "Last load:  %s\r\n"
             "FPGA:       %s\r\n"
             "Firmware:   built " __DATE__ "\r\n",
             loader_message(), hw_fpga_running() ? "running" : "not running (CDONE is low)");
    return text;
}

void tud_msc_inquiry_cb(uint8_t lun, uint8_t vendor[8], uint8_t product[16], uint8_t rev[4])
{
    (void)lun;
    memcpy(vendor, "DifNif  ", 8);
    memcpy(product, "FPGA image      ", 16);
    memcpy(rev, "1.0 ", 4);
}

bool tud_msc_test_unit_ready_cb(uint8_t lun)
{
    if (drive_out) {
        tud_msc_set_sense(lun, SCSI_SENSE_NOT_READY, 0x3A, 0x00);   // no medium
        return false;
    }
    return true;
}

void tud_msc_capacity_cb(uint8_t lun, uint32_t *count, uint16_t *size)
{
    (void)lun;
    *count = FAT_SECTORS;
    *size = FAT_SECTOR;
}

int32_t tud_msc_read10_cb(uint8_t lun, uint32_t lba, uint32_t offset, void *buf, uint32_t n)
{
    static uint8_t sector[FAT_SECTOR];
    (void)lun;
    lba += offset / FAT_SECTOR;
    offset %= FAT_SECTOR;
    if (lba >= FAT_SECTORS) return -1;
    if (n > FAT_SECTOR - offset) n = FAT_SECTOR - offset;
    ghostfat_read(lba, sector, info_text());
    memcpy(buf, sector + offset, n);
    return (int32_t)n;
}

int32_t tud_msc_write10_cb(uint8_t lun, uint32_t lba, uint32_t offset, uint8_t *buf, uint32_t n)
{
    static uint8_t sector[FAT_SECTOR];
    (void)lun;
    lba += offset / FAT_SECTOR;
    offset %= FAT_SECTOR;
    if (lba >= FAT_SECTORS) return -1;
    if (n > FAT_SECTOR - offset) n = FAT_SECTOR - offset;
    memcpy(sector + offset, buf, n);
    t_write = hw_ms();
    if (offset + n == FAT_SECTOR) loader_sector(sector);
    return (int32_t)n;
}

int32_t tud_msc_scsi_cb(uint8_t lun, uint8_t const cmd[16], void *buf, uint16_t n)
{
    (void)cmd; (void)buf; (void)n;
    tud_msc_set_sense(lun, SCSI_SENSE_ILLEGAL_REQUEST, 0x20, 0x00);
    return -1;
}

// After a load, take the "disk" out and put it back once the computer has
// finished writing, so that it reads the new INFO.TXT and forgets the file
// it thinks it stored
static void drive_task(void)
{
    static unsigned seen;
    uint32_t now = hw_ms();

    if (loader_changes() != seen && !drive_out && now - t_write > 1500) {
        seen = loader_changes();
        drive_out = true;
        t_out = now;
    } else if (drive_out && now - t_out > 2500) {
        drive_out = false;
    }
}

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

    tusb_init();

    unsigned seen = 0;
    bool was_running = false;
    enum loader_state last = LD_IDLE;
    say("DifNif USB chip started");
    while (true) {
        tud_task();
        loader_poll();
        serial_task();
        drive_task();
        led_task();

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

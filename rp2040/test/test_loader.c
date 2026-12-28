// Runs the loader and the made-up drive on a computer, against a model of
// the FPGA's configuration flash. test_loader.py calls this; see there.
//
//   test_loader drive OUT            write the whole drive's contents to OUT
//   test_loader load UF2 IMAGE CASE  load a UF2 file, and check the result
//
// Copyright (c) 2026 thenetworkinglab
// SPDX-License-Identifier: CERN-OHL-S-2.0 OR GPL-2.0-or-later

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../ghostfat.h"
#include "../loader.h"

static const char *fault = "";
static int errors;
static bool is(const char *f) { return strcmp(fault, f) == 0; }
static void bad(const char *what) { printf("  MODEL: %s\n", what); errors++; }

// ---- The board ----
static uint32_t now_us;
static bool taken, started_with_image;
static uint8_t mem[FPGA_FLASH_SIZE];
static uint8_t image[FPGA_FLASH_SIZE];
static size_t image_len;

uint32_t hw_ms(void) { return now_us / 1000; }
void hw_wait_us(uint32_t us) { now_us += us; }
bool hw_board_powered(void) { return !is("unpowered"); }

// ---- The flash: SST26VF080A as the FPGA leaves it, asleep, protected ----
static bool selected, asleep = true, wel, protect = true, reset_armed;
static uint32_t busy_until;
static uint8_t cmd[4 + FLASH_PAGE + 8];
static size_t cmd_n;
static int erases[FPGA_FLASH_SIZE / FLASH_SECTOR];

static bool busy(void) { return (int32_t)(busy_until - now_us) > 0; }
static uint32_t cmd_addr(void) { return (uint32_t)cmd[1] << 16 | (uint32_t)cmd[2] << 8 | cmd[3]; }

void hw_flash_take(void)
{
    if (is("unpowered")) bad("drove the pins of a board with no power");
    taken = true;
}

void hw_flash_release(void)
{
    if (selected) bad("released with CS# low");
    if (busy() && !is("stuckbusy")) bad("released while the flash was busy");
    taken = false;
    started_with_image = image_len && memcmp(mem, image, image_len) == 0;
}

bool hw_fpga_running(void)
{
    return !taken && started_with_image && !is("nostart");
}

void hw_flash_cs(bool active)
{
    if (!taken) bad("used the flash without taking it");
    if (active) {
        if (selected) bad("CS# low twice");
        selected = true;
        cmd_n = 0;
        return;
    }
    selected = false;
    if (is("noanswer") || !cmd_n) return;
    uint8_t op = cmd[0];
    if (asleep) {
        if (op == 0xAB) asleep = false;
        return;
    }
    if (busy()) {
        if (op != 0x05) bad("command while busy");
        return;
    }
    if (op == 0x99) {
        if (!reset_armed) bad("reset without reset enable");
        protect = true;
        wel = false;
    }
    reset_armed = op == 0x66;
    if (op == 0x06) wel = true;
    if (op == 0x01 && wel) {
        if (!is("protected")) protect = cmd[1] & 0x3C;
        wel = false;
        busy_until = now_us + 10000;
    }
    if (op == 0x20) {
        uint32_t a = cmd_addr();
        if (cmd_n != 4) bad("erase length");
        if (!wel) bad("erase without write enable");
        if (protect) bad("erase while protected");
        if (a % FLASH_SECTOR || a >= FPGA_FLASH_SIZE) bad("erase address");
        else {
            memset(mem + a, 0xFF, FLASH_SECTOR);
            erases[a / FLASH_SECTOR]++;
        }
        wel = false;
        busy_until = now_us + (is("stuckbusy") ? 60000000 : 25000);
    }
    if (op == 0x02) {
        uint32_t a = cmd_addr();
        if (cmd_n != 4 + FLASH_PAGE) bad("program length");
        if (!wel) bad("program without write enable");
        if (protect) bad("program while protected");
        if (a % FLASH_PAGE || a >= FPGA_FLASH_SIZE) bad("program address");
        else for (size_t i = 0; i < FLASH_PAGE; i++) mem[a + i] &= cmd[4 + i];
        if (is("badbit") && a == 0x3000) mem[a + 7] ^= 0x10;
        wel = false;
        busy_until = now_us + 1500;
    }
}

void hw_flash_xfer(const uint8_t *tx, uint8_t *rx, size_t n)
{
    static const uint8_t id[3] = { 0xBF, 0x26, 0x18 };
    if (!selected) bad("transfer with CS# high");
    for (size_t i = 0; i < n; i++, cmd_n++) {
        if (cmd_n < sizeof cmd) cmd[cmd_n] = tx ? tx[i] : 0;
        uint8_t out = 0xFF;
        if (is("noanswer")) out = 0xFF;
        else if (cmd_n == 0 || asleep) out = 0xFF;
        else if (cmd[0] == 0x05) out = (uint8_t)(busy() | wel << 1 | (protect ? 0x1C : 0));
        else if (busy()) out = 0xFF;
        else if (cmd[0] == 0x9F) out = cmd_n <= 3 ? id[cmd_n - 1] : 0;
        else if (cmd[0] == 0x03 && cmd_n >= 4) out = mem[(cmd_addr() + cmd_n - 4) % FPGA_FLASH_SIZE];
        if (rx) rx[i] = out;
        now_us += 1;
    }
}

// ---- Cases ----
static uint8_t *uf2;
static size_t blocks;

static void sector(size_t i) { loader_sector(uf2 + 512 * i); loader_poll(); now_us += 500; }

static void settle(void)
{
    for (int i = 0; i < 8000; i++) { now_us += 1000; loader_poll(); }
}

static void expect(enum loader_state s, const char *text)
{
    settle();
    printf("  %s\n", loader_message());
    if (loader_state() != s) { printf("  WRONG STATE %d, wanted %d\n", loader_state(), s); errors++; }
    if (!strstr(loader_message(), text)) { printf("  WRONG MESSAGE, wanted \"%s\"\n", text); errors++; }
    if (taken) { printf("  FPGA LEFT IN RESET\n"); errors++; }
    if (s == LD_OK && memcmp(mem, image, image_len)) { printf("  FLASH WRONG\n"); errors++; }
}

static uint8_t *slurp(const char *name, size_t *len)
{
    FILE *f = fopen(name, "rb");
    if (!f) { perror(name); exit(2); }
    fseek(f, 0, SEEK_END);
    *len = (size_t)ftell(f);
    rewind(f);
    uint8_t *p = malloc(*len + 1);
    if (fread(p, 1, *len, f) != *len) exit(2);
    fclose(f);
    return p;
}

static void shuffled(void)
{
    size_t *o = malloc(blocks * sizeof *o);
    for (size_t i = 0; i < blocks; i++) o[i] = i;
    for (size_t i = blocks - 1; i > 0; i--) {
        size_t j = (size_t)rand() % (i + 1), t = o[i];
        o[i] = o[j];
        o[j] = t;
    }
    for (size_t i = 0; i < blocks; i++) {
        sector(o[i]);
        if (i % 7 == 0) sector(o[i / 2]);                   // repeats
        if (i % 5 == 0) {                                   // the filesystem's own writes
            uint8_t junk[512];
            for (size_t k = 0; k < sizeof junk; k++) junk[k] = (uint8_t)rand();
            loader_sector(junk);
        }
    }
    free(o);
}

int main(int argc, char **argv)
{
    if (argc == 3 && !strcmp(argv[1], "drive")) {
        FILE *f = fopen(argv[2], "wb");
        uint8_t b[512];
        for (uint32_t i = 0; i < FAT_SECTORS; i++) {
            ghostfat_read(i, b, loader_message());
            fwrite(b, 1, sizeof b, f);
        }
        return fclose(f) != 0;
    }
    if (argc != 5 || strcmp(argv[1], "load")) return 2;
    size_t len;
    uf2 = slurp(argv[2], &len);
    blocks = len / 512;
    uint8_t *img = slurp(argv[3], &image_len);
    memcpy(image, img, image_len);
    free(img);
    fault = argv[4];
    for (size_t i = 0; i < sizeof mem; i++) mem[i] = (uint8_t)rand();       // an old image
    now_us = 3000000;

    if (is("inorder")) {
        for (size_t i = 0; i < blocks; i++) sector(i);
        expect(LD_OK, "OK: ");
        for (size_t i = 0; i < sizeof erases / sizeof *erases; i++)
            if (erases[i] != (i * FLASH_SECTOR < image_len)) { printf("  ERASES WRONG\n"); errors++; break; }
    } else if (is("shuffled")) {
        shuffled();
        expect(LD_OK, "OK: ");
    } else if (is("twice")) {
        for (size_t i = 0; i < blocks; i++) sector(i);
        for (size_t i = 0; i < 20; i++) sector(i);          // straight after: ignored
        expect(LD_OK, "OK: ");
        asleep = protect = true;                            // the FPGA has booted since
        shuffled();
        expect(LD_OK, "OK: ");
    } else if (is("interrupted")) {
        for (size_t i = 0; i < blocks / 2; i++) sector(i);
        expect(LD_FAILED, "blocks arrived");
        asleep = protect = true;
        for (size_t i = 0; i < blocks; i++) sector(i);
        expect(LD_OK, "OK: ");
    } else {
        static const struct { const char *name, *text; } f[] = {
            { "noanswer", "doesn't answer" }, { "protected", "write-protected" },
            { "stuckbusy", "didn't erase" }, { "badbit", "read back wrong at 0x03000" },
            { "unpowered", "no power" }, { "nostart", "didn't start" },
            { "wrongfile", "not an FPGA image" },
        };
        const char *text = NULL;
        for (size_t i = 0; i < sizeof f / sizeof *f; i++) if (is(f[i].name)) text = f[i].text;
        if (!text) return 2;
        if (is("wrongfile")) for (size_t i = 0; i < blocks; i++) uf2[512 * i + 28] ^= 1;
        if (is("stuckbusy")) { sector(0); busy_until = now_us; }
        for (size_t i = is("stuckbusy"); i < blocks; i++) sector(i);
        expect(LD_FAILED, text);
        if (loader_changes() != 1) { printf("  REPORTED %u TIMES\n", loader_changes()); errors++; }
    }
    free(uf2);
    return errors != 0;
}

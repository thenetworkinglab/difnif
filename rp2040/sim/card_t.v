// The USB chip's firmware with an SD card, without the FPGA: the drive as a
// computer uses it, and what happens when things go wrong. See sim.sh
//
// Copyright (c) 2026 thenetworkinglab
// SPDX-License-Identifier: CERN-OHL-S-2.0 OR GPL-2.0-or-later

`timescale 1ns / 1ps

module card_t;
    parameter real ODLY = 14.0;         // the card's output delay
    parameter real TOH = 0.0;
    parameter real PIN_DLY = 3.0;
    parameter real PHASE = 0.0;
    parameter MEM_BLOCKS = 2048;
    parameter CARD_BLOCKS = 4096;
    parameter PART = 0;                 // 1 transfers, 2 card trouble, 3 handover; 0 all

    reg         vbus = 0, cdone = 1, let_go = 1;
    reg [31:0]  mv = 0;
    wire        sd_req, sd_sel, pfail, uart;
    reg         sd_rel = 0;
    wire [5:0]  card_side, usb_side;
    wire [5:0]  fpga_side = 6'b11111z;
    pullup (fpga_side[0]);

    usbchip #(.PIN_DLY(PIN_DLY), .PHASE(PHASE)) chip (
        .vbus(vbus), .ps2_mv(mv), .uart_tx(uart), .uart_rx(1'b1), .cdone(cdone),
        .sd_req(sd_req), .sd_rel(sd_rel), .pfail(pfail), .sd_sel(sd_sel),
        .sd_clk(usb_side[0]), .sd_cmd(usb_side[1]), .sd_d(usb_side[5:2]));

    // The FPGA's side of the handover, taking a moment
    always @(sd_req) if (let_go) sd_rel <= #20000 sd_req;

    wire [5:0] fpga_bus;
    assign fpga_bus = {5'bz, 1'b0};     // its clock, low
    sdswitch sw (.s(sd_sel), .a(card_side), .b1(fpga_bus), .b2(usb_side));
    pullup pu [4:0] (card_side[5:1]);
    // While the switch moves nothing drives the clock, and it stays where it was
    assign (weak1, weak0) card_side[0] = 1'b0;

    // The card, which can be taken out
    reg in = 1;
    wire card_clk = in ? card_side[0] : 1'b0;
    wire [4:0] card_lines;
    tranif1 ti [4:0] (card_side[5:1], card_lines, in);
    pullup pc [4:0] (card_lines);
    sdcard_model #(.MEM_BLOCKS(MEM_BLOCKS), .CARD_BLOCKS(CARD_BLOCKS), .ODLY(ODLY), .TOH(TOH)) card (
        .sd_clk(card_clk), .cmd(card_lines[0]), .dat(card_lines[4:1]));

    integer tests = 0, failed = 0, i, k, bad, b0, e0;
    reg     this_ok;
    reg [7:0] b_below, b_above;         // the bytes on either side of a write
    localparam PLUG = 1, UNPLUG = 2, READY = 3, CAPACITY = 4, READ = 5, WRITE = 6, EJECT = 7;

    task fail(input [8*100-1:0] why);
        begin
            $display("        %0s (result %0d, sense %h)", why, $usb_result, $usb_sense);
            this_ok = 0;
        end
    endtask

    task op(input integer what, input integer lun, input integer lba, input integer n);
        begin
            $usb_op(what, lun, lba, n);
            while ($usb_busy) #1000;
        end
    endtask

    task check(input [8*100-1:0] name);
        begin
            tests = tests + 1;
            if (card.errors != e0) fail("the card objected");
            if (!this_ok) failed = failed + 1;
            $display("%0s: %0s", this_ok ? "ok  " : "FAIL", name);
            $fflush;
            if (!this_ok && $test$plusargs("stop")) $finish;
            this_ok = 1;
            e0 = card.errors;
        end
    endtask

    function [7:0] pat(input integer a, input integer s);
        pat = (a * 7 + (a >> 9) * 13 + (a >> 3) + s) ^ (a >> 5);
    endfunction

    // The SD card (drive 1) ready, or not, within this many ms
    task wait_ready(input ready, input integer ms);
        integer t;
        begin
            op(READY, 1, 0, 0);
            for (t = 0; t < ms * 4 && ($usb_result == 0) != ready; t = t + 1) begin
                #250000;
                op(READY, 1, 0, 0);
            end
            if (($usb_result == 0) != ready) fail(ready ? "the drive isn't ready" : "the drive is still there");
            if (!ready && $usb_sense != 16'h023A) fail("not 'no medium'");
        end
    endtask

    task rd(input integer lba, input integer n);
        begin
            for (i = 0; i < n * 512; i = i + 1) $usb_put(i, 8'hEE);
            op(READ, 1, lba, n);
            if ($usb_result != 0) fail("read failed");
            bad = 0;
            for (i = 0; i < n * 512; i = i + 1)
                if ($usb_get(i) !== {24'd0, card.mem_rd(lba * 512 + i)}) bad = bad + 1;
            if (bad) begin
                $display("        %0d bytes wrong", bad);
                this_ok = 0;
            end
        end
    endtask

    task wr(input integer lba, input integer n, input integer s);
        begin
            for (i = 0; i < n * 512; i = i + 1) $usb_put(i, pat(i, s));
            op(WRITE, 1, lba, n);
            if ($usb_result != 0) fail("write failed");
            bad = 0;
            for (i = 0; i < n * 512; i = i + 1)
                if (card.mem[lba * 512 + i] !== pat(i, s)) bad = bad + 1;
            // and nothing on either side of it
            if (card.mem[lba * 512 - 1] !== b_below) bad = bad + 1;
            if (card.mem[(lba + n) * 512] !== b_above) bad = bad + 1;
            if (bad) begin
                $display("        %0d bytes wrong", bad);
                this_ok = 0;
            end
        end
    endtask
    task wr_keep(input integer lba, input integer n, input integer s);
        begin
            b_below = card.mem[lba * 512 - 1];
            b_above = card.mem[(lba + n) * 512];
            wr(lba, n, s);
        end
    endtask

    initial begin
        this_ok = 1;
        e0 = 0;
        for (k = 0; k < MEM_BLOCKS * 512; k = k + 1) card.mem[k] = pat(k, 99);
        #100000;
        vbus = 1;
        op(PLUG, 0, 0, 0);
        if ($usb_result != 2) fail("not set up with two drives");
        check("plugged in: a serial port and two drives");
        op(READY, 0, 0, 0);
        if ($usb_result != 0) fail("the image drive isn't ready");
        op(READ, 0, 0, 1);
        if ($usb_result != 0 || $usb_get(510) != 8'h55 || $usb_get(511) != 8'hAA) fail("no boot sector");
        check("the FPGA image drive still works");
        wait_ready(1, 60);
        check("the card is lent, started and shown");
        if (PART == 0 || PART == 1) transfers;
        if (PART == 0 || PART == 2) card_trouble;
        if (PART == 0 || PART == 3) handover;
        #1000000;
        if ($chip_errors != 0) begin
            failed = failed + 1;
            $display("FAIL: %0d errors from the simulated chip", $chip_errors);
        end
        $display("RESULT: tests=%0d failed=%0d", tests, failed);
        $finish;
    end

    task transfers;
        begin
            op(CAPACITY, 1, 0, 0);
            if ($usb_result != 0 || $usb_count != CARD_BLOCKS) fail("wrong size");
            check("its size");
            rd(0, 1);                check("read 1 block");
            rd(5, 2);                check("read 2 blocks");
            rd(100, 32);             check("read 32 blocks");
            rd(700, 100);            check("read 100 blocks");
            rd(CARD_BLOCKS - 1, 1);  check("read the last block");
            rd(CARD_BLOCKS - 8, 8);  check("read the last 8 blocks");
            wr_keep(9, 1, 1);        check("write 1 block");
            rd(8, 3);                check("read it back");
            wr_keep(201, 2, 2);      check("write 2 blocks");
            wr_keep(300, 70, 3);     check("write 70 blocks");
            rd(298, 80);             check("read them back");
            op(READ, 1, CARD_BLOCKS - 1, 2);
            if ($usb_result != 1 || $usb_sense != 16'h0521) fail("not refused");
            check("a read past the end is refused");
            op(WRITE, 1, CARD_BLOCKS, 1);
            if ($usb_result != 1 || $usb_sense != 16'h0521) fail("not refused");
            rd(3, 1);
            check("so is a write, and it carries on after");
        end
    endtask

    task card_trouble;
        begin
            card.corrupt_read = 1;
            k = card.n_reads;
            rd(40, 4);
            if (card.corrupt_read) fail("the bad block wasn't read");
            if (card.n_reads != k + 2) fail("it wasn't read again");
            check("a block with a bad CRC is read again");
            card.reject_write = 1;
            wr_keep(500, 5, 4);
            if (card.reject_write) fail("the refused block wasn't written");
            check("a block the card refuses is written again");
            card.reject_write = 1;
            wr_keep(510, 1, 8);
            check("the same for a write of only one");
            card.power_cycle;
            rd(60, 3);
            check("a card that has lost its place is started again");
            card.power_cycle;
            wr_keep(600, 3, 5);
            check("and again, for a write");
            card.busy_clks = 60000;
            wr_keep(620, 2, 6);
            card.busy_clks = 200;
            check("a card that's busy for 5 ms after each block");
            // Taken out, and put back
            in = 0;
            op(READ, 1, 0, 1);
            if ($usb_result != 1) fail("read a card that isn't there");
            wait_ready(0, 40);
            e0 = card.errors;
            check("card taken out: no medium");
            card.power_cycle;
            in = 1;
            wait_ready(1, 300);
            rd(0, 3);
            check("card put back: ready again");
        end
    endtask

    task handover;
        begin
            // Ejected: the FPGA gets it back, until the cable is plugged in again
            op(EJECT, 1, 0, 0);
            wait_ready(0, 5);
            if (sd_sel || sd_req) fail("the FPGA hasn't got it back");
            #8000000 if (sd_sel || sd_req) fail("asked for it again");
            check("ejected: the FPGA has the card");
            op(UNPLUG, 0, 0, 0);
            vbus = 0;
            #25000000 vbus = 1;
            op(PLUG, 0, 0, 0);
            wait_ready(1, 60);
            rd(50, 4);
            check("plugged in again: the card is back");
            // The PS/2 comes on, rising over 5 ms
            for (mv = 0; mv < 5000; mv = mv + 100) #100000;
            if (sd_sel || sd_req) fail("the FPGA hasn't got it back");
            wait_ready(0, 1);
            op(READ, 1, 0, 1);
            if ($usb_result != 1 || $usb_sense != 16'h023A) fail("a read wasn't refused");
            check("the PS/2 comes on: the FPGA has the card at once");
            if (pfail) fail("power failing?");
            #6000000 if (sd_sel || sd_req) fail("asked for it with the PS/2 on");
            mv = 4300;
            #1000000 if (!pfail) fail("a falling supply not reported");
            check("the PS/2's supply falls: power-fail");
            for (mv = 4300; mv > 0; mv = mv - 100) #50000;
            #100000 if (sd_req) fail("asked for the card too soon");
            wait_ready(1, 80);
            if (pfail) fail("still says power-fail");
            rd(0, 2);
            check("the PS/2 is off: USB has the card again");
            // The PS/2 comes on during a long write
            for (i = 0; i < 256 * 512; i = i + 1) $usb_put(i, pat(i, 7));
            $usb_op(WRITE, 1, 1000, 256);
            #5000000 mv = 5000;
            while ($usb_busy) #1000;
            if ($usb_result != 1 || $usb_sense != 16'h023A) fail("the write wasn't stopped");
            if (sd_sel || sd_req) fail("the FPGA hasn't got it back");
            if (card.state != 4) fail("the card wasn't left ready");
            check("the PS/2 comes on during a write: stopped cleanly");
            mv = 0;
            wait_ready(1, 100);
            rd(990, 20);
            check("off again: the card is back");
            // The FPGA doesn't let go
            let_go = 0;
            sd_rel = 0;
            op(EJECT, 1, 0, 0);
            op(UNPLUG, 0, 0, 0);
            vbus = 0;
            #25000000 vbus = 1;
            op(PLUG, 0, 0, 0);
            #25000000 if (sd_sel) fail("took it anyway");
            if (!$usb_said("waiting for the FPGA to let go")) fail("didn't say so");
            check("an FPGA that won't let go keeps the card");
            cdone = 0;
            wait_ready(1, 80);
            rd(1, 1);
            check("an FPGA that isn't running needn't be asked");
            cdone = 1;
            let_go = 1;
            sd_rel = sd_req;
        end
    endtask

    reg [80*8-1:0] vcd;
    initial if ($value$plusargs("vcd=%s", vcd)) begin
        $dumpfile(vcd);
        $dumpvars(0, sd_sel, usb_side, card_side, sd_req, sd_rel);
        $dumpvars(1, card);
    end

    initial begin
        #3_000_000_000;
        $display("RESULT: TIMEOUT");
        $finish;
    end
endmodule

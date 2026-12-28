// The board around the USB chip, for simulation: the simulated RP2040
// (chip.c) with its pins' delays and pulls, and the SD card's bus switches
//
// Copyright (c) 2026 thenetworkinglab
// SPDX-License-Identifier: CERN-OHL-S-2.0 OR GPL-2.0-or-later

`timescale 1ns / 1ps

// Rev P3's RP2040 with the board's resistors on its pins. PIN_DLY is each
// way through a pad and its track
module usbchip #(parameter real PIN_DLY = 3.0, parameter real PHASE = 0.0) (
    input  wire       vbus,         // a computer's 5 V
    input  wire [31:0] ps2_mv,      // the PS/2's 5 V, in mV
    output wire       uart_tx,
    input  wire       uart_rx,
    input  wire       cdone,
    output wire       sd_req,
    input  wire       sd_rel,
    output wire       pfail,
    output wire       sd_sel,
    inout  wire       sd_clk,
    inout  wire       sd_cmd,
    inout  wire [3:0] sd_d
);
    reg clk = 1'b0;                 // 125 MHz
    initial #(1.0 + PHASE) forever #4 clk = ~clk;

    wire [29:0] pad, in_d;
    reg  [29:0] o = 0, oe = 0, up = 0, dn = 30'h3FFFFFFF;
    wire [29:0] o_d, oe_d;
    assign #(PIN_DLY) o_d = o;
    assign #(PIN_DLY) oe_d = oe;
    assign #(PIN_DLY) in_d = pad;

    genvar g;
    generate
        for (g = 0; g < 30; g = g + 1) begin : p
            assign pad[g] = oe_d[g] ? o_d[g] : 1'bz;
            assign (weak1, weak0) pad[g] = up[g] ? 1'b1 : dn[g] ? 1'b0 : 1'bz;
        end
    endgenerate

    // Until its firmware runs, the chip's pull-down and the FPGA's pull-up
    // are about as strong as each other. Low is the worse for the FPGA
    assign uart_tx = oe_d[4] ? o_d[4] : 1'b0;
    assign pad[5] = uart_rx;
    pullup r9 (pad[6]);             // CRESET
    assign pad[7] = cdone;
    assign sd_req = pad[8];
    assign pad[9] = sd_rel;
    assign pfail = pad[10];
    assign (pull1, pull0) pad[11] = 1'b0;   // the switches' 10k pull-down
    assign sd_sel = pad[11];
    assign pad[22] = vbus;
    tran t0 (pad[16], sd_clk);
    tran t1 (pad[17], sd_cmd);
    tran t2 [3:0] (pad[21:18], sd_d);

    always @(posedge clk) $chip_step(in_d, ps2_mv, o, oe, up, dn);
endmodule

// The two 74CBTLV3257s: S low joins A to B1 (the FPGA), high to B2 (USB)
module sdswitch (
    input  wire       s,
    inout  wire [5:0] a,
    inout  wire [5:0] b1,
    inout  wire [5:0] b2
);
    // Up to 5.3 ns to switch; it lets go before it joins
    wire on1, on2;
    assign #(5.3, 1.0) on1 = ~s;
    assign #(5.3, 1.0) on2 = s;
    tranif1 t1 [5:0] (a, b1, on1);
    tranif1 t2 [5:0] (a, b2, on2);
endmodule

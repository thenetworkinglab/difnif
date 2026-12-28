// DifNif
//
// Copyright (c) 2021 Eric Schlaepfer
// This work is licensed under CERN-OHL-S-2.0.
// Modified 2026 by thenetworkinglab: fixes to write capture, channel
// reset, 8-bit reads and DMA arbitration; burst DMA, the bus release time
// and the sector buffer's connections added.
// Changes by date: CHANGELOG.md and the git history.
//

`default_nettype none

// POS bypass: card always enabled, POS registers not visible to the host.
// Build with -DMCA_USE_POS to enable the POS registers instead.
`ifndef MCA_USE_POS
`define MCA_NO_POS
`endif

module mcabus #(
    // (fork) 1: honour POS 4's bus release time after another device's
    // -PREEMPT (the processor build). 0: let go at once, as before.
    parameter PREEMPT_HOLD = 0
) (
    input clk,
    input chreset,


    input chreset_l,

    input cmd_l,        // Command clock
    input s0_w_l,       // S0 aka write#
    input s1_r_l,       // S1 aka read#
    input m_io_l,       // memory / IO# transfer
    input cd_setup_l,   // Card setup mode
    input addr_sel_l,   // Card address selected
    input [3:0] bus_a,  // Truncated address bus (register select)
    input sbhe_l,       // With bus_a0, selects 8 or 16 bit transfer
    output cd_ds16_l,   // Assert low to request 16-bit transfer
    output cd_chrdy_l,  // Channel ready (inserts wait states)
    output cd_sfdbk_l,  // Card selected feedback

    inout[15:0]bus_d,   // Bidirectional data bus
    output data_dir,    // Data bus buffer direction control. 0=in, 1=out
`ifdef DIFNIF_P3
    // Rev P3: the upper byte's transceiver (U7) has its own direction line.
    // It drives D8-D15 only in 16-bit cycles (-CD DS 16 asserted, -SBHE
    // low); on 8-bit reads (POS, BSR, ISR) a 32-bit planar copies D0-D7
    // there itself (finding 16), so U7 has to stay off.
    output data_dir_hi,
`endif

    output irq14_l,     // Interrupt line

    input arb_gnt_l,    // DMA arbitration/grant mode
    input tc_l,         // DMA terminate count
    input [3:0]arb,     // DMA arbitration bus inputs
    input burst_l,      // DMA burst request input
    input preempt_l,    // DMA preempt request input
    output [3:0]arb_o,  // DMA arbitration control line outputs
    output burst_o_l,   // DMA burst request output
    output preempt_o_l, // DMA preempt request output

    output test1,
    output test2,
    input test3,
    output [3:0] tbus,  // test bus

    // Wiring from Teensy
    output [7:0] t_atn,   // Attention data to Teensy
    output t_atn_full,    // So Teensy can tell when host writes it
    input t_atn_read,     // So we can clear flag when Teensy reads it

    input [7:0] t_isr_out, // Interrupt byte from Teensy
    output t_isr_full,     // So Teensy can tell when host reads it
    input t_isr_write,     // So we can set flag when Teensy writes it

    output [15:0] t_cifr, // Command iface data to Teensy
    output t_cifr_full,   // So Teensy can tell when host writes it
    input t_cifr_read,    // So we can clear flag when Teensy reads it

    input [15:0] t_sifr_out, // Status iface data from Teensy
    output t_sifr_full,      // So Teensy can tell when host reads it
    input t_sifr_write,      // So we can set flag when Teensy writes it
    input t_sifr_clear,      // Teensy drops an unread status word (fork)

    output [15:0] t_dreg_out, // DREG data to Teensy
    input [15:0] t_dreg_in,   // DREG data from Teensy
    input t_treq_set,         // Set by Teensy (flag bit)
    output t_treq,            // So teensy can monitor flag status
    output t_treq_16,         // Set by MCA bus transfer to indicate 16-bit

    // Flags
    output t_hard_reset,
    input t_cmd_in_progress,
    input t_busy_clear,
    input t_clear_all,        // Clears all flag bits

    output [39:0] t_pos_regs,
    output [15:0] t_host_diag,  // (fork) for the Teensy: BSR reads, BCR, IRQ 14

    // Sector buffer (sectorbuf.v)
    input buf_mode,           // DREG transfers go through the buffer
    input buf_h_ready,        // a word is ready (disk read) or there's room (disk write)
    input buf_h_more,         // ...and still will be after the transfer in progress
    input [15:0] buf_h_rdata, // the word for the host
    output buf_h_ev,          // a DREG access has completed (one clock)
    output clear_all_o,

    // Burst DMA (fork, stage 2)
    input burst_en,           // Teensy register 15 bit 0, synchronized
    input isr_gate            // Teensy register 15 bit 2, synchronized
`ifdef DIFNIF_CPU
    // PREEMPT_HOLD: bit 2 set overrides POS 4's release time with bits 1:0.
    // Processor build only, so the Teensy build stays bit-identical.
    , input [2:0] hold_ovr
`endif
    );

    // Declared early: used before their definitions below
    reg flag_isr = 1'b0;
    reg [15:0] reg_dreg_write = 16'h0000; // Data register (MCA bus write direction only)
    wire control_int_enable;
    wire dma_selected;
    wire addressed;
    reg la_sbhe_l;
    reg la_cd_setup_l;
    reg [3:0] la_addr;
    reg la_addressed;
    reg la_write;
    reg la_read;
    reg la_dma_selected;

    // Writable registers
    localparam REG_CIFR_L = 4'd0;
    localparam REG_CIFR_H = 4'd1;
    localparam REG_BCR = 4'd2;
    localparam REG_ATN = 4'd3;

    // Readable registers
    localparam REG_SIFR_L = 4'd0;
    localparam REG_SIFR_H = 4'd1;
    localparam REG_BSR = 4'd2;
    localparam REG_ISR = 4'd3;

    // Read/write register
    localparam REG_DREG = 4'd4;

    // Unused signals (for now)
    assign cd_chrdy_l = 1'b1;

    // Registers
    reg [15:0] reg_cifr = 16'h0000;
    reg [7:0] reg_atn = 8'h00;

    // Interrupt request line
    assign irq14_l = !(flag_isr & control_int_enable);

    assign t_atn = reg_atn;
    assign t_cifr = reg_cifr;
    assign t_dreg_out = reg_dreg_write;

    // Flags
    reg flag_atn = 1'b0;
    reg flag_busy = 1'b0;
    reg flag_ci_full = 1'b0;
    reg flag_si_full = 1'b0;
    reg flag_treq = 1'b0;
    reg flag_treq_16 = 1'b0;

    // Outputs to Teensy
    assign t_atn_full = flag_atn;
    assign t_isr_full = flag_isr;
    assign t_cifr_full = flag_ci_full;
    assign t_sifr_full = flag_si_full;
    assign t_treq_16 = flag_treq_16;
    assign t_treq = flag_treq;

    /*
     ** Registers and handshaking interface **
    */

    // Signal to clear flags -- sync it up.
    reg clear_all = 1'b0;
    always @ (posedge clk) begin
        clear_all <= t_clear_all | t_hard_reset;
    end

    // Host-side events. Each host cycle that writes a mailbox register, or
    // reads one the Teensy is waiting on, flips a toggle on the rising edge
    // of -CMD, after the write data has been stored (see "Data input
    // latches"). The 50 MHz domain sees each flip as exactly one event, so
    // back-to-back cycles can't merge, and the Teensy never sees a flag
    // before the data behind it.
    reg tg_atn = 1'b0;      // host wrote ATN
    reg tg_cifr = 1'b0;     // host wrote CIFR
    reg tg_isr = 1'b0;      // host read ISR
    reg tg_sifr = 1'b0;     // host read SIFR
    reg tg_treq = 1'b0;     // host or DMA accessed DREG

    // A DMA I/O cycle only ever touches DREG, whatever address is on the bus
    wire la_io = la_addressed & la_cd_setup_l & ~la_dma_selected;

    always @ (posedge cmd_l) begin
        if (la_io & la_write & (la_addr == REG_ATN))    tg_atn  <= ~tg_atn;
        if (la_io & la_write & (la_addr == REG_CIFR_L)) tg_cifr <= ~tg_cifr;
        if (la_io & la_read  & (la_addr == REG_ISR))    tg_isr  <= ~tg_isr;
        if (la_io & la_read  & (la_addr == REG_SIFR_L)) tg_sifr <= ~tg_sifr;
        if ((la_io & (la_read | la_write) & (la_addr == REG_DREG)) | la_dma_selected)
            tg_treq <= ~tg_treq;
    end

    // Two synchronizer stages, then a third to detect each flip
    reg [2:0] s_atn = 3'b000;
    reg [2:0] s_cifr = 3'b000;
    reg [2:0] s_isr = 3'b000;
    reg [2:0] s_sifr = 3'b000;
    reg [2:0] s_treq = 3'b000;

    always @ (posedge clk) begin
        s_atn  <= {s_atn[1:0], tg_atn};
        s_cifr <= {s_cifr[1:0], tg_cifr};
        s_isr  <= {s_isr[1:0], tg_isr};
        s_sifr <= {s_sifr[1:0], tg_sifr};
        s_treq <= {s_treq[1:0], tg_treq};
    end

    wire ev_atn  = s_atn[2] ^ s_atn[1];
    wire ev_cifr = s_cifr[2] ^ s_cifr[1];
    wire ev_isr  = s_isr[2] ^ s_isr[1];
    wire ev_sifr = s_sifr[2] ^ s_sifr[1];
    wire ev_treq = s_treq[2] ^ s_treq[1];
    assign buf_h_ev = ev_treq;
    assign clear_all_o = clear_all;

    // Teensy-side strobes
    reg [1:0] reg_t_atn_read;
    reg [1:0] reg_t_busy_clear;
    reg [1:0] reg_t_sifr_clear = 2'b00;
    reg [1:0] reg_t_cifr_read;
    reg [1:0] reg_t_isr_write;
    reg [1:0] reg_t_sifr_write;
    reg [1:0] reg_treq_set;

    always @ (posedge clk) begin
        reg_t_atn_read <= {reg_t_atn_read[0], t_atn_read};
        reg_t_busy_clear <= {reg_t_busy_clear[0], t_busy_clear};
        reg_t_sifr_clear <= {reg_t_sifr_clear[0], t_sifr_clear};
        reg_t_cifr_read <= {reg_t_cifr_read[0], t_cifr_read};
        reg_t_isr_write <= {reg_t_isr_write[0], t_isr_write};
        reg_t_sifr_write <= {reg_t_sifr_write[0], t_sifr_write};
        reg_treq_set <= {reg_treq_set[0], t_treq_set};
    end

    // ATN register full: set when the host writes ATN, cleared when the
    // Teensy reads it
    always @ (posedge clk) begin
        if (clear_all || (reg_t_atn_read == 2'b10)) begin
            flag_atn <= 1'b0;
        end else if (ev_atn) begin
            flag_atn <= 1'b1;
        end
    end

    // Busy flag: Set when ATN written to. Cleared by Teensy
    always @ (posedge clk) begin
        if (clear_all || (reg_t_busy_clear == 2'b10)) begin
            flag_busy <= 1'b0;
        end else if (ev_atn) begin
            flag_busy <= 1'b1;
        end
    end

    // Command Interface Register Full
    always @ (posedge clk) begin
        if (clear_all || (reg_t_cifr_read == 2'b10)) begin
            flag_ci_full <= 1'b0;
        end else if (ev_cifr) begin
            flag_ci_full <= 1'b1;
        end
    end

    // ISR register full: set when the Teensy writes it, cleared once the
    // host's read of it has finished
    always @ (posedge clk) begin
        if (clear_all || ev_isr) begin
            flag_isr <= 1'b0;
        end else if (reg_t_isr_write == 2'b01) begin
            flag_isr <= 1'b1;
        end
    end

    // Status Interface Register Full
    // Clear register at end of MCA transaction, or when the Teensy drops a
    // word the host left unread (fork)
    // Set register when Teensy latches new value
    always @ (posedge clk) begin
        if (clear_all || ev_sifr || (reg_t_sifr_clear == 2'b10)) begin
            flag_si_full <= 1'b0;
        end else if (reg_t_sifr_write == 2'b01) begin
            flag_si_full <= 1'b1;
        end
    end

    // Data register transfer request: set by the Teensy, cleared at the end
    // of each host or DMA access to DREG
    // We can tell if it is an 8-bit or 16-bit transfer if la_sbhe_l is low
    always @ (posedge clk) begin
        if (clear_all || ev_treq) begin
            flag_treq <= 1'b0;
        end else if (reg_treq_set == 2'b10) begin
            flag_treq <= 1'b1;
        end

        if (clear_all) begin
            flag_treq_16 <= 1'b0;
        end else begin
            flag_treq_16 <= ~la_sbhe_l;
        end
    end

    // Test outputs
//    assign test1 = flag_treq;
//    assign test2 = t_treq_set;
//    assign tbus = {treq_clear1, 1'b0, 1'b0};
    // (the test outputs are assigned at the end of the module)
    // "fixed" when i probe treq_clear.
    // Signal treq_clear1 never asserts.


    /*
     ** Microchannel status registers **
    */

    wire [7:0] reg_bsr; // Assembled from assign statement
    reg [7:0] reg_bcr = 8'h00;
    reg tg_bcr = 1'b0;          // (fork) host wrote BCR

    // Control lines
    wire control_dma_enable;


    // Basic Status Register
    // Transfer request: from the Teensy's flag, or from the sector buffer
    wire treq = buf_mode ? buf_h_ready : flag_treq;
    assign reg_bsr = {control_dma_enable, flag_isr, t_cmd_in_progress, flag_busy,
                      flag_si_full, flag_ci_full, treq, flag_isr};

    // Channel reset (CHRESET, active high) from the planar returns the card
    // to its power-on state, as it does every adapter. The registers written
    // by bus cycles (BCR, POS 2-4) and the arbitration state reset
    // asynchronously; this synchronized copy clears the flags and tells the
    // Teensy, through the hard-reset flag, to restart. Without it the card
    // kept its settings and any pending DMA request across a reset whenever
    // it stayed powered while the host didn't (Teensy on USB).
    reg [1:0] s_chreset = 2'b00;
    always @ (posedge clk) begin
        s_chreset <= {s_chreset[0], chreset};
    end

    // Basic Control Register
    assign t_hard_reset = reg_bcr[7] | s_chreset[1]; // Resets the MCU
    // DMA enable, cleared at terminal count (fork, below)
    wire dma_tc_off;
    assign control_dma_enable = reg_bcr[1] & ~dma_tc_off; // Set to allow DMA operation
    assign control_int_enable = reg_bcr[0]; // Set to en irq14 line to assert



    /*
     ** Microchannel Interface Implementation below **
    */

    // POS registers.
    wire [15:0] reg_pos01 = 16'hDF9F;
// LSB is card enable bit FIXME: add debug mode?
`ifdef MCA_NO_POS
    localparam [7:0] POS2_DEFAULT = 8'b0_1_1110_0_1; // Card enabled, 3510, arb e, fairness on
`else
    localparam [7:0] POS2_DEFAULT = 8'b0_1_1110_0_0; // Card disabled, 3510, arb e, fairness on
`endif
    reg [7:0] reg_pos2 = POS2_DEFAULT;
    reg [7:0] reg_pos3 = 8'b0_0_00_0000;
    reg [7:0] reg_pos4 = 8'b00000_00_0;

    wire card_enable = reg_pos2[0];
    wire [3:0] arb_level = reg_pos2[5:2]; // DMA arbitration level

    assign t_pos_regs = {reg_pos4, reg_pos3, reg_pos2, reg_pos01};

    // (fork) DMA enable is reset at terminal count. With POS 3 bit 6 at 0
    // ("Reset DMA Enable at Terminal Count", which the 55SX and Model 70
    // set), the card stops asking for DMA once -TC has ended a DMA transfer
    // to it, until the host writes BCR again (IBM DASD Storage Interface
    // Specification, Figures 4 and 10: "to prevent unsolicited DMA requests
    // after activation of terminal count"). OS/2 1.1 relies on it: it leaves
    // DMA enabled, sends the next read, and programs the DMA controller only
    // when "data transfer ready" arrives. A card that asks for the bus
    // before that wins it with no DMA cycle to follow, and the PS/2 stops.
    // PS/2 builds only: the ThinkPad build has no POS registers.
    reg [2:0] s_bcrw = 3'b000;
    reg [1:0] s_tco = 2'b00;
    reg tc_off = 1'b0;
    always @ (posedge clk) begin
        s_bcrw <= {s_bcrw[1:0], tg_bcr};
        // -TC need only arrive 30 ns before -CMD rises (T52), after the
        // cycle's status may already have changed (T9/T10), so use the
        // DMA selection latched at -CMD falling
        s_tco <= {s_tco[0], ~tc_l & la_dma_selected};
        if (s_chreset[1] | (s_bcrw[2] ^ s_bcrw[1]))
            tc_off <= 1'b0;
`ifdef MCA_NO_POS
`else
        if (s_tco[1] & ~reg_pos3[6])
            tc_off <= 1'b1;
`endif
    end
    assign dma_tc_off = tc_off;

    // (fork) What the host is doing, for diagnosing a host that stops
    // (OS/2 1.1): a count of its BSR reads, so the Teensy can tell polling
    // from waiting for an interrupt, plus the BCR enables and IRQ 14 as
    // the card drives it. Read by the Teensy at register 15 bits 15-3.
    reg tg_bsr = 1'b0;
    always @ (posedge cmd_l)
        if (la_io & la_read & (la_addr == REG_BSR)) tg_bsr <= ~tg_bsr;
    reg [2:0] s_bsr = 3'b000;
    reg [7:0] bsr_reads = 8'h00;
    always @ (posedge clk) begin
        s_bsr <= {s_bsr[1:0], tg_bsr};
        if (s_bsr[2] ^ s_bsr[1]) bsr_reads <= bsr_reads + 8'd1;
    end


    // DMA
    // arb_o = 4 outputs to drive arbitration bus
    // arb = 4 inputs to monitor status of arb bus
    // preempt_o_l = output to drive preempt signal
    // preempt_l = input to monitor preempt signal
    // burst_o_l = output to drive burst signal
    // burst_l = input to monitor burst signal
    // arb_gnt_l = input to monitor arbitration and grant cycle
    // tc_l = input to monitor for last cycle in burst

    // A DREG access (including a DMA transfer) that the 50 MHz domain hasn't
    // absorbed yet. It rises as -CMD rises and falls one clock after
    // flag_treq clears, so dma_requested can't glitch between them.
    reg s_treq3 = 1'b0;
    always @ (posedge clk) begin
        s_treq3 <= s_treq[2];
    end
    wire treq_pending = tg_treq ^ s_treq3;

    // Drop the request as soon as the transfer's -CMD rises rather than when
    // flag_treq clears 40-60 ns later: the next arbitration can start 30 ns
    // after the end of a transfer (T41), and bidding with a request that has
    // already been serviced would fetch a word the Teensy isn't ready for.
    // With the sector buffer (fork) the card can keep bidding through the
    // end of a transfer when the buffer holds the next word (or room for
    // it): the buffer moves on within about 100 ns, long before the next
    // transfer can reach the card. It stops after the last one.
    wire treq_now = buf_mode ? (treq_pending ? buf_h_more : buf_h_ready)
                             : (flag_treq & ~treq_pending);
    // (fork) With isr_gate, no DMA request while an interrupt is pending
    // (ISR not yet read by the host). OS/2 1.1 enables DMA before it has
    // handled "data transfer ready" and programmed the DMA controller; a
    // request then wins the bus with no DMA cycle to follow, and the PS/2
    // stops.
    wire dma_requested = control_dma_enable & treq_now & card_enable & ~(isr_gate & flag_isr);
    //wire dma_requested = test3; // & cmd_l? FIXME: & card_enable
    reg dma_cycle = 1'b0; // latch is set when we are in a dma cycle
    wire arb_won;

    wire [3:0] arb_comp;
    wire [3:0] arb_output;

    genvar i;
    generate
        for (i = 0; i < 4; i = i + 1) begin:m
            assign arb_o[i] = ~(arb_won | (dma_cycle & arb_gnt_l)) | arb_output[i];
            assign arb_comp[i] = ~arb_level[i] | arb[i];
        end
    endgenerate

    assign arb_output[3] = arb_level[3];
    assign arb_output[2] = arb_level[2] | ~arb_comp[3];
    assign arb_output[1] = arb_level[1] | ~arb_comp[3] | ~arb_comp[2];
    assign arb_output[0] = arb_level[0] | ~arb_comp[3] | ~arb_comp[2] | ~arb_comp[1];

    assign arb_won =  dma_cycle & arb_comp[3] & arb_comp[2] & arb_comp[1] & arb_comp[0];
    reg la_arb_won = 1'b0;

    //FIXME: may need to prevent DMA access during our own IO ops.

    always @ (negedge arb_gnt_l or posedge chreset) begin
        if (chreset)
            la_arb_won <= 1'b0;
        else
            la_arb_won <= arb_won;
    end

    // DMA cycle begins and ends when arb/gnt pulses high.
    always @ (posedge arb_gnt_l or posedge chreset) begin
        if (chreset)
            dma_cycle <= 1'b0;
        else
            dma_cycle <= dma_requested;
    end

    // Deassert preempt as soon as we win arbitration
    assign preempt_o_l = ~(dma_requested & ~la_arb_won);

    // Burst DMA (fork, stage 2). With the sector buffer on and bursts
    // allowed (Teensy register 15), the card holds -BURST from the grant, so
    // the DMA controller moves word after word without arbitrating again
    // (IBM PS/2 Model 50/60 Technical Reference, Figures 2-28 and 2-43).
    //   T43  -BURST low within 50 ns of ARB/-GNT going low: decided at the
    //        grant edge, through logic only.
    //   T56  -BURST high at least 35 ns before the last I/O cycle's -CMD
    //        rises. The card only lets go just after a transfer has gone
    //        through the buffer, about 100 ns after its -CMD rose and two
    //        bus cycles before the next I/O cycle can end, so the DMA
    //        controller does exactly one more transfer. It lets go when that
    //        one will use the last word ready (or the last space), when
    //        another device asserts -PREEMPT, after BURST_MAX words, or once
    //        -TC has been seen.
    //   T54  -BURST released within 30 ns of -TC: -TC gates it directly.
    //   T40  bus given up within 7.8 us of another device's -PREEMPT: within
    //        one transfer.
    // A burst only starts with two or more words (or spaces) ready and
    // nobody else waiting, and doesn't restart within the same grant.
    // BURST_MAX follows IBM's own DBA-ESDI drives, which burst 64 words at a
    // time (DASD Storage Interface Specification, 3.4.2).
    localparam [6:0] BURST_MAX = 7'd64;

    reg [1:0] s_gnt = 2'b00;        // synchronized: ARB/-GNT high (arbitrating)
    reg [1:0] s_pre = 2'b00;        // -PREEMPT active
    reg [1:0] s_tc = 2'b00;         // -TC active
    reg [3:0] own_pre = 4'h0;       // the card itself drove -PREEMPT lately
    reg pend_q = 1'b0;
    always @ (posedge clk) begin
        s_gnt <= {s_gnt[0], arb_gnt_l};
        s_pre <= {s_pre[0], ~preempt_l};
        s_tc <= {s_tc[0], ~tc_l};
        own_pre <= {own_pre[2:0], ~preempt_o_l};
        pend_q <= treq_pending;
    end
    wire other_pre = s_pre[1] & ~|own_pre;

    // (fork) Bus release time (IBM DASD interface spec 3.4.3.3, POS 4 bits
    // 2:1): 00 let go of -BURST at once after another device's -PREEMPT, 01
    // carry on for 3 us, 1x for 6 us, "to reduce the total bus arbitration
    // cycle". The burst then stops after the transfer in progress, well
    // inside T40 (7.8 us). On a Model 70 the system board preempts about
    // 1.3 us into every grant, so letting go at once costs about a quarter
    // of the bus time in arbitration. Only with PREEMPT_HOLD (processor build).
`ifdef DIFNIF_CPU
    wire [1:0] hold_sel = hold_ovr[2] ? hold_ovr[1:0] : reg_pos4[2:1];
    wire [8:0] hold_clks = (hold_sel == 2'b00) ? 9'd0 : (hold_sel == 2'b01) ? 9'd150 : 9'd300;
    reg  [8:0] pre_cnt = 9'd0;      // 50 MHz clocks since another device's -PREEMPT
    always @ (posedge clk) begin
        if (s_gnt[1] || !other_pre) pre_cnt <= 9'd0;
        else if (pre_cnt != 9'd511) pre_cnt <= pre_cnt + 9'd1;
    end
    wire pre_due = (PREEMPT_HOLD == 0) ? other_pre : (other_pre && pre_cnt >= hold_clks);
`define MCA_PRE_STOP pre_due
`else
`define MCA_PRE_STOP other_pre
`endif
    wire absorbed = pend_q & ~treq_pending;     // a transfer just went through the buffer

    reg burst_ok = 1'b0;            // a burst could start now
    reg burst_stop = 1'b0;          // let go of -BURST for the rest of this grant
    reg [6:0] burst_n = 7'd0;       // transfers so far in this grant
    always @ (posedge clk) begin
        burst_ok <= burst_en & buf_mode & control_dma_enable & card_enable &
                    buf_h_more & ~treq_pending & ~other_pre;
        if (s_gnt[1]) begin
            burst_stop <= 1'b0;
            burst_n <= 7'd0;
        end else begin
            if (absorbed) burst_n <= burst_n + 7'd1;
            if (s_tc[1] | (absorbed & (~buf_h_more | `MCA_PRE_STOP | ~buf_mode |
                                       (burst_n == BURST_MAX - 7'd2))))
                burst_stop <= 1'b1;
        end
    end

    // Decided at the grant, like la_arb_won
    reg burst_cycle = 1'b0;
    always @ (negedge arb_gnt_l or posedge chreset) begin
        if (chreset)
            burst_cycle <= 1'b0;
        else
            burst_cycle <= arb_won & burst_ok;
    end
    // -TC may last only 40 ns (T52, T53), less than the 50 MHz logic takes
    // to set burst_stop, so its falling edge also latches the release until
    // the next arbitration
    reg tc_seen = 1'b0;
    wire tc_seen_rst = arb_gnt_l | chreset;
    always @ (negedge tc_l or posedge tc_seen_rst) begin
        if (tc_seen_rst)
            tc_seen <= 1'b0;
        else
            tc_seen <= 1'b1;
    end
    assign burst_o_l = ~(burst_cycle & arb_won & ~arb_gnt_l & ~burst_stop & tc_l & ~tc_seen);

    // dma_selected acts like another address select. This should enable access
    // by the bus to the DREG.
    assign dma_selected = arb_won & ~m_io_l & ~arb_gnt_l;

    // Only support IO ports. Only respond when not in reset.
    // A disabled card answers only setup (POS) cycles.
`ifdef MCA_NO_POS
    assign addressed = (~addr_sel_l & card_enable) & ~m_io_l & ~chreset;
`else
    assign addressed = ((~addr_sel_l & card_enable) | ~cd_setup_l) & ~m_io_l & ~chreset;
`endif

    // Data bus steering
    // MCA uses signals a0, cd_ds16_l, sbhe_l
    // Drive cd_ds16_l for register 0/1 (SIFR/CIFR). Also for register 4 (low byte of DREG).
    // Accessing the high byte of the DREG in 8-bit mode will not work (the Teensy transfers
    // data either 8 bits or 16 bits at a time depending on SBHE)
    // This is purely combinational.
    // Note that POS registers can be 8 bit only, so that's nice.
    assign cd_ds16_l = ~(cd_setup_l & addressed &
                         ((bus_a[3:1] == 3'b000) |
                          (bus_a[3:0] == 4'b0100)) | dma_selected);

    // Card selected feedback: required whenever the card is selected by the
    // processor or DMA controller, but not by -CD SETUP. Like -CD DS 16 it
    // comes from the unlatched decode (IBM Figure 2-34, notes 1 and 3).
    assign cd_sfdbk_l = ~(cd_setup_l & addressed | dma_selected);

    // Address, status and byte enables are latched on the falling edge of
    // -CMD. They are guaranteed valid for only 30 ns after it (T9, T10).
    reg la_data_read;
`ifdef DIFNIF_P3
    reg la_word = 1'b0;     // a 16-bit cycle: the upper byte lane is the card's
`endif

    always @ (negedge cmd_l) begin
        la_addr <= bus_a;
        la_cd_setup_l <= cd_setup_l;
        la_sbhe_l <= sbhe_l;
        la_addressed <= addressed;
        la_write <= ~s0_w_l;
        la_read <= ~s1_r_l;

        la_data_read <= ~s1_r_l & (addressed | dma_selected);
`ifdef DIFNIF_P3
        la_word <= ~cd_ds16_l & ~sbhe_l;
`endif
        //la_data_read <= ~s1_r_l & (addressed | dma_selected) & cd_setup_l; // Use this to disable POS
        la_dma_selected <= dma_selected;
    end

    // Data input latches
    // Write data is stored on the rising edge of -CMD. It is guaranteed
    // valid only 0 ns before -CMD falls (T17), but for 30 ns after -CMD
    // rises (T18).
    always @ (posedge cmd_l) begin
        // SBHE: useful really only when the host writes to us. Only write to the upper byte
        // when this is asserted low.
        if (la_write & (la_addressed | la_dma_selected)) begin
            if (la_cd_setup_l & card_enable) begin
                if (~la_dma_selected) begin
                    case (la_addr)
                        REG_CIFR_L  : reg_cifr <= la_sbhe_l ? {reg_cifr[15:8], bus_d[7:0]} : bus_d;
                        REG_CIFR_H  : reg_cifr <= la_sbhe_l ? reg_cifr : {bus_d[15:8], reg_cifr[7:0]};
                        // REG_BCR: see below
                        REG_ATN     : reg_atn  <= bus_d[7:0];
                        REG_DREG    : reg_dreg_write <= la_sbhe_l ? {reg_dreg_write[15:8], bus_d[7:0]} : bus_d;
                        // Doesn't make sense to access the high byte alone of REG_DREG
                    endcase
                end else begin
                    // DMA ignores address
                    reg_dreg_write <= la_sbhe_l ? {reg_dreg_write[15:8], bus_d[7:0]} : bus_d;
                end
            end
        end
    end

    // The registers the BIOS sets up, the BCR and POS 2-4, stored the same
    // way but returned to their power-on values by a channel reset
    always @ (posedge cmd_l or posedge chreset) begin
        if (chreset) begin
            reg_bcr <= 8'h00;
            reg_pos2 <= POS2_DEFAULT;
            reg_pos3 <= 8'h00;
            reg_pos4 <= 8'h00;
        end else if (la_write & (la_addressed | la_dma_selected)) begin
            if (la_cd_setup_l & card_enable) begin
                if (~la_dma_selected && la_addr == REG_BCR) begin
                    reg_bcr <= bus_d[7:0];
                    tg_bcr <= ~tg_bcr;
                end
            end else if (~la_cd_setup_l) begin
                case (la_addr)
                    4'h2       : reg_pos2 <= bus_d[7:0];
                    4'h3       : reg_pos3 <= bus_d[7:0];
                    4'h4       : reg_pos4 <= bus_d[7:0];
                endcase
            end
        end
    end

    // Data output: present data at the data output depending on the address
    // This is qualified by the data output gate
    reg [15:0] data_out;
    wire [15:0] dreg_in = buf_mode ? buf_h_rdata : t_dreg_in;
    assign bus_d = data_dir ? data_out : 16'bZ;
    assign data_dir = la_data_read & ~cmd_l & (card_enable | ~la_cd_setup_l); // Read mode; only when CMD is low.
`ifdef DIFNIF_P3
    assign data_dir_hi = data_dir & la_word;
`endif

    // Data output mux
    // 8-bit reads (POS, BSR, ISR) put the byte on both D0-D7 and D8-D15.
    // The data belongs on D0-D7, but both data buffers share one direction
    // pin, so the card can't leave D8-D15 alone. A 32-bit planar (Model 70)
    // copies D0-D7 onto D8-D15 itself for odd addresses; if the card drove
    // anything else there it would win, and the 70 read the ID as FF9F.
    always @ (*) begin
        if (la_cd_setup_l == 1'b0) begin
            case (la_addr)
                4'h0    : data_out <= {2{reg_pos01[7:0]}};
                4'h1    : data_out <= {2{reg_pos01[15:8]}};
                4'h2    : data_out <= {2{reg_pos2}};
                4'h3    : data_out <= {2{reg_pos3}};
                4'h4    : data_out <= {2{reg_pos4}};
                default     : data_out <= 16'hFFFF;
            endcase
        end else begin
            if (~la_dma_selected) begin
                case (la_addr)
                    // 16-bit read from location 0.
                    // SBHE=0, A0=0: write bits 15:0 since upper 8 bits enabled.
                    // SBHE=1, A0=0: only write bits 7:0
                    REG_SIFR_L      : data_out <= la_sbhe_l ? {8'hFF, t_sifr_out[7:0]} : t_sifr_out;
                    // SBHE=0, A0=1: only write bits 15:8
                    // SBHE=1, A0=1: invalid
                    REG_SIFR_H      : data_out <= la_sbhe_l ? 16'hFFFF : {t_sifr_out[15:8], 8'hFF};
                    REG_BSR         : data_out <= {2{reg_bsr}};
                    REG_ISR         : data_out <= {2{t_isr_out}};
                    REG_DREG        : data_out <= la_sbhe_l ? {8'hFF, dreg_in[7:0]} : dreg_in;
                    default         : data_out <= 16'hFFFF;
                endcase
            end else begin
                data_out <= la_sbhe_l ? {8'hFF, dreg_in[7:0]} : dreg_in;
            end
        end
    end

    // (fork) Host diagnostics for the Teensy (register 15), see above:
    // bits: 15-9 BSR reads, 8 the card drives -PREEMPT, 7 it holds the bus
    // (granted to it), 6 it is requesting the bus, 5 IRQ 14, 4 BCR interrupt
    // enable, 3 DMA enable (as used, after -TC), 1 DMA enable was reset by -TC
    assign t_host_diag = {bsr_reads[6:0], ~preempt_o_l, arb_won & ~arb_gnt_l, dma_requested, ~irq14_l,
                          control_int_enable, control_dma_enable, 1'b0, dma_tc_off, 1'b0};

    // Test outputs, on the SD card pins (J4 pins 3, 19, 18, 17, 16, 15 on the
    // 72-pin board). Normally driven low. "make PROBES=1" copies bus signals
    // there instead, for a scope: J4 pins 4-14 are labelled with bus signals
    // but not routed on Rev P2. Not for releases.
`ifdef DIFNIF_PROBES
    assign test1 = cmd_l;               // J4-3:  -CMD, every bus cycle
    assign test2 = arb_gnt_l;           // J4-19: ARB/-GNT
    assign tbus = {treq_now,            // J4-15: the card wants the bus (or another word)
                   dma_selected,        // J4-16: a DMA cycle for this card
                   ~preempt_o_l,        // J4-17: the card drives -PREEMPT (high = requesting)
                   preempt_l};          // J4-18: -PREEMPT on the bus
`else
    assign test1 = 1'b0;
    assign test2 = 1'b0;
    assign tbus = 4'b0;
`endif

endmodule

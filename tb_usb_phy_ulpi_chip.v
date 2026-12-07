//-----------------------------------------------------------------------------
// tb_usb_phy_ulpi_chip.v - chip-level smoke test of usb_phy_ulpi_chip
//                          (usb_ulpi_pad_ring + usb_phy_ulpi_digital)
//
// Run (Icarus Verilog; needs the X-FAB pad model, skipped without X-FAB/):
//   iverilog -g2005 -I "Tests/USB ULPI Mouse" -o sim_phy_chip \
//            X-FAB/VLG_PRIMITIVES.v X-FAB/BBSUD8F.v \
//            usb_clk_gen.v usb_pll_lock_det.v usb_pwr_seq.v \
//            usb_bit_stuffer.v usb_nrzi_encoder.v usb_tx_serializer8.v \
//            usb_tx_path.v usb_tx_holding.v usb_tx_sync_mux.v usb_tx_datapath.v \
//            usb_ulpi_input_capture.v usb_ulpi_reg_access.v usb_ulpi_reg_file.v \
//            usb_ulpi_burst_mux.v usb_ulpi_bus_owner.v usb_ulpi_core.v usb_ulpi_rx_handler.v \
//            usb_ulpi_rxcmd_gen.v usb_ulpi_out_arbiter.v usb_ulpi_rx_path.v usb_ulpi_phy_if.v \
//            usb_afe_trim_regs.v usb_mode_term_ctrl.v usb_ulpi_phy_top.v \
//            usb_afe_tx_if8.v usb_tx_piso.v usb_afe_rx_if.v usb_rx_elastic_buffer.v \
//            usb_rx_hs_frontend.v usb_rx_hs_sipo.v usb_rx_fsls_sampler.v usb_rx_fsls_dpll.v \
//            usb_rx_decoder8.v usb_rx_datapath.v usb_rx_status_flt.v usb_rx_status_sync.v \
//            usb_line_state.v usb_phy_ulpi_digital.v usb_ulpi_pad_ring.v usb_phy_ulpi_chip.v \
//            tb_usb_phy_ulpi_chip.v
//   vvp sim_phy_chip
//
// What it checks (the packet paths are covered by tb_ams_mouse_shadow /
// tb_ams_msc_shadow through the same usb_phy_ulpi_digital; the pads and the
// register map in depth by tb_usb_ulpi_phy_pads):
//   1. before the supplies are good: iso_en = 1, DIR pin high, no CLK edge,
//      AFE driver / receiver enables off;
//   2. power-up with a PLL stand-in (clk_bit runs PLL_START after pll_en):
//      bias_en -> pll_en -> lock -> CLK pin at 60 MHz, iso_en 0, DIR released;
//      fb_div = 20 for REFSEL 01;
//   3. register access through the pads: Vendor / Product ID, Scratch,
//      PWR_STAT (3Dh) = RUN with pll_lock;
//   4. mode wiring: XcvrSelect HS -> RX_EN / CDR_EN on, back to FS -> off;
//      host mode (OTG Control pull-downs) -> dp/dm_pulldown_en;
//   5. status wiring: FS receivers rxdp_a / rxdm_a -> Debug LineState;
//      VBUS / ID comparators -> USB Interrupt Status;
//   6. TX wiring: a Link TX packet in FS mode drives fs_oe, never hs_tx_en;
//   7. RESETB through its pad: Scratch back to 00h, power state and CLKOUT kept;
//   8. supply loss (pwr_good low): iso_en, DIR high, CLK stopped low, pll_en
//      and bias_en off; power-up again and registers back at reset values.
//
// ULPI pads: the BBSUD8F model has ~0 delay, so the board / pad delays of
//   constraints/usb_phy.sdc are added on the Link side as in
//   AFE/ams/ams_ulpi_phy.v (CLK pin + T_CKO, PHY outputs + T_OUT, Link
//   outputs + T_IN); see the CKO_LEAD discussion there.
//-----------------------------------------------------------------------------
`timescale 1ns/1ps
`include "ulpi_tb_template.v"

module tb_usb_phy_ulpi_chip;
    parameter real HALF      = 1.0416667;   // 480 MHz
    parameter real T_REF     = 41.666667;   // 24 MHz
    parameter real T_CKO     = 3.8;
    parameter real T_OUT     = 3.0;
    parameter real T_IN      = 1.0;
    parameter real PLL_START = 5000.0;      // PLL stand-in: clk_bit starts 5 us after pll_en

    integer errors = 0, checks = 0;
    task check(input cond, input [8*64-1:0] msg);
        begin
            checks = checks + 1;
            if (cond) $display("[%0t] TB OK   : %0s", $time, msg);
            else begin errors = errors + 1; $display("[%0t] TB ERROR: %0s", $time, msg); end
        end
    endtask

    // ---------------- clocks, supplies ----------------
    reg osc = 1'b0;
    always #(HALF) osc = ~osc;
    reg ref_clk = 1'b0;
    always #(T_REF / 2.0) ref_clk = ~ref_clk;

    reg por_n = 1'b0, pwr_good = 1'b0, resetb = 1'b0;
    wire pll_en;
    reg  pll_on = 1'b0;                     // PLL stand-in, changes while osc is low
    always @(posedge pll_en) begin #(PLL_START); if (pll_en) @(negedge osc) pll_on = 1'b1; end
    always @(negedge pll_en) @(negedge osc) pll_on = 1'b0;
    wire clk_bit = osc & pll_on;

    // ---------------- AFE side ----------------
    reg  rxdp_a = 1'b0, rxdm_a = 1'b0, rxrcv_a = 1'b0, squelch_a = 1'b1, disc_a = 1'b0;
    reg  a_vbus_vld_a = 1'b0, sess_vld_a = 1'b0, sess_end_a = 1'b1, id_gnd_a = 1'b0;
    wire bias_en, ldo_en, iso_en, refsel_err, rx_en_hs, cdr_en;
    wire hs_tx_p, hs_tx_n, hs_tx_en, fs_oe, fs_dat, fs_se0, fs_ls;
    wire dp_pullup_en, dm_pullup_en, hs_term_en, dp_pulldown_en, dm_pulldown_en;
    wire [4:0] fb_div;
    wire [7:0] otg_ctrl;
    wire [3:0] trim_tx_amp, atb_sel;
    wire [2:0] trim_hs_term, trim_rx_vth, trim_rx_hyst, trim_sq_vth, trim_disc_vth;
    wire [2:0] trim_cdr_icp, trim_pll_icp;
    wire [1:0] trim_cdr_band;
    wire       ana_lpbk, soft_reset, rx_overrun, nand_tree_out;

    // ---------------- chip pins ----------------
    wire       PAD_ULPI_CLK, PAD_ULPI_DIR, PAD_ULPI_NXT, PAD_ULPI_STP, PAD_RESETB;
    wire [7:0] PAD_ULPI_DATA;
    assign PAD_RESETB = resetb;

    usb_phy_ulpi_chip dut (
        .PAD_ULPI_CLK(PAD_ULPI_CLK), .PAD_ULPI_DATA(PAD_ULPI_DATA), .PAD_ULPI_DIR(PAD_ULPI_DIR),
        .PAD_ULPI_NXT(PAD_ULPI_NXT), .PAD_ULPI_STP(PAD_ULPI_STP), .PAD_RESETB(PAD_RESETB),
        .clk_bit(clk_bit), .ref_clk(ref_clk), .por_n(por_n), .pwr_good(pwr_good), .pg18a(1'b1),
        .refsel(2'b01),
        .bias_en(bias_en), .ldo_en(ldo_en), .pll_en(pll_en), .iso_en(iso_en),
        .fb_div(fb_div), .refsel_err(refsel_err),
        .hs_tx_p(hs_tx_p), .hs_tx_n(hs_tx_n), .hs_tx_en(hs_tx_en),
        .fs_oe(fs_oe), .fs_dat(fs_dat), .fs_se0(fs_se0), .fs_ls(fs_ls),
        .dp_pullup_en(dp_pullup_en), .dm_pullup_en(dm_pullup_en), .hs_term_en(hs_term_en),
        .dp_pulldown_en(dp_pulldown_en), .dm_pulldown_en(dm_pulldown_en),
        .rx_en_hs(rx_en_hs), .cdr_en(cdr_en), .clk_rx(1'b0), .hs_rxd_a(1'b1),
        .squelch_a(squelch_a), .disc_a(disc_a),
        .rxdp_a(rxdp_a), .rxdm_a(rxdm_a), .rxrcv_a(rxrcv_a),
        .a_vbus_vld_a(a_vbus_vld_a), .sess_vld_a(sess_vld_a), .sess_end_a(sess_end_a),
        .id_gnd_a(id_gnd_a), .alt_int(1'b0), .otg_ctrl(otg_ctrl),
        .trim_tx_amp(trim_tx_amp), .trim_hs_term(trim_hs_term),
        .trim_rx_vth(trim_rx_vth), .trim_rx_hyst(trim_rx_hyst),
        .trim_sq_vth(trim_sq_vth), .trim_disc_vth(trim_disc_vth),
        .trim_cdr_icp(trim_cdr_icp), .trim_cdr_band(trim_cdr_band), .trim_pll_icp(trim_pll_icp),
        .atb_sel(atb_sel), .ana_lpbk(ana_lpbk),
        .soft_reset(soft_reset), .rx_overrun(rx_overrun), .nand_tree_out(nand_tree_out));

    // ---------------- Link side of the board (pad / trace delays) ----------------
    wire       l_clk, l_dir, l_nxt, l_stp;
    wire [7:0] l_data;
    assign #(T_CKO) l_clk = PAD_ULPI_CLK;
    assign #(T_OUT) l_dir = PAD_ULPI_DIR;
    assign #(T_OUT) l_nxt = PAD_ULPI_NXT;
    assign #(T_OUT) l_data = PAD_ULPI_DIR ? PAD_ULPI_DATA : 8'bz;
    wire       l_drv = u_link.data_oe & ~l_dir;
    wire [7:0] l_dpad;
    wire       l_dpad_en;
    assign #(T_IN) l_dpad    = u_link.data_o;
    assign #(T_IN) l_dpad_en = l_drv;
    assign PAD_ULPI_DATA = l_dpad_en ? l_dpad : 8'bz;
    assign #(T_IN) PAD_ULPI_STP = l_stp;

    ulpi_link_bfm #(.NXT_TIMEOUT(4000)) u_link (
        .clk(l_clk), .dir(l_dir), .nxt(l_nxt), .data(l_data), .stp(l_stp));

    // ---------------- monitors ----------------
    integer clk_edges = 0;
    always @(posedge PAD_ULPI_CLK) clk_edges = clk_edges + 1;
    integer fs_oe_hi = 0, hs_en_hi = 0;
    always @(posedge fs_oe)    fs_oe_hi = fs_oe_hi + 1;
    always @(posedge hs_tx_en) hs_en_hi = hs_en_hi + 1;

    task wait_dir_low(input real tmax, output ok);
        real t0;
        begin
            t0 = $realtime; ok = 0;
            while (!ok && ($realtime - t0) < tmax) begin
                #(100.0);
                if (PAD_ULPI_DIR === 1'b0) ok = 1;
            end
        end
    endtask

    real    t_a, t_b;
    reg     ok;
    reg [7:0] rd;
    integer e0, i;

    initial begin
        if ($test$plusargs("dump")) begin
            $dumpfile("tb_usb_phy_ulpi_chip.vcd");
            $dumpvars(0, tb_usb_phy_ulpi_chip);
        end

        // ---- 1. supplies off ----------------------------------------------------
        #(1000.0); por_n = 1'b1; resetb = 1'b1;
        #(2000.0);
        check(iso_en === 1'b1 && bias_en === 1'b0 && pll_en === 1'b0, "1. supplies off: iso_en 1, bias / pll off");
        check(PAD_ULPI_DIR === 1'b1, "1. DIR pin held high");
        check(clk_edges == 0 && PAD_ULPI_CLK === 1'b0, "1. no CLK edge");
        check(rx_en_hs === 1'b0 && cdr_en === 1'b0 && hs_tx_en === 1'b0 && fs_oe === 1'b0,
              "1. AFE enables off");
        check(ldo_en === 1'b1, "1. ldo_en = por_n");

        // ---- 2. power-up ----------------------------------------------------------
        pwr_good = 1'b1; t_a = $realtime;
        @(posedge bias_en); check(1'b1, "2. bias_en");
        @(posedge pll_en);  check(($realtime - t_a) > 9000.0, "2. pll_en after the bias time");
        check(fb_div == 5'd20 && refsel_err === 1'b0, "2. fb_div 20 for REFSEL 01");
        check(PAD_ULPI_DIR === 1'b1 && iso_en === 1'b1, "2. DIR held, isolated while the PLL starts");
        wait_dir_low(200000.0, ok);
        check(ok, "2. DIR released after lock");
        $display("[%0t] TB      : PHY ready %0.1f us after pwr_good", $time, ($realtime - t_a) / 1000.0);
        check(iso_en === 1'b0, "2. iso_en 0");
        @(posedge PAD_ULPI_CLK); t_a = $realtime;
        repeat (60) @(posedge PAD_ULPI_CLK); t_b = $realtime;
        check((t_b - t_a) > 999.0 && (t_b - t_a) < 1001.0, "2. CLK pin at 60 MHz");

        // ---- 3. registers through the pads -----------------------------------------
        u_link.link_check_reg(`ULPI_REG_VENDOR_ID_LOW,   8'h24, 8'hFF);
        u_link.link_check_reg(`ULPI_REG_VENDOR_ID_HIGH,  8'h04, 8'hFF);
        u_link.link_check_reg(`ULPI_REG_PRODUCT_ID_LOW,  8'h07, 8'hFF);
        u_link.link_check_reg(`ULPI_REG_PRODUCT_ID_HIGH, 8'h00, 8'hFF);
        u_link.link_reg_write(`ULPI_REG_SCRATCH, 8'h5A);
        u_link.link_reg_read(`ULPI_REG_SCRATCH, rd);   check(rd == 8'h5A, "3. Scratch 5Ah");
        u_link.link_reg_read(6'h3D, rd);               check(rd[5:0] == 6'h15, "3. PWR_STAT: RUN, pll_lock, no pll_err");

        // ---- 4. mode wiring ---------------------------------------------------------
        u_link.link_reg_write(`ULPI_REG_FUNC_CTRL, 8'h40);           // HS, OpMode 00, SuspendM
        u_link.link_idle(4);
        check(rx_en_hs === 1'b1 && cdr_en === 1'b1, "4. HS: RX_EN / CDR_EN on");
        u_link.link_reg_write(`ULPI_REG_OTG_CTRL, 8'h00);            // no pull-downs (reset: 06h)
        u_link.link_reg_write(`ULPI_REG_FUNC_CTRL, 8'h45);           // FS, TermSelect (reset value)
        u_link.link_idle(4);
        check(rx_en_hs === 1'b0 && cdr_en === 1'b0, "4. FS: RX_EN / CDR_EN off");
        check(dp_pullup_en === 1'b1 && dp_pulldown_en === 1'b0 && dm_pulldown_en === 1'b0,
              "4. FS device: DP pull-up only");
        u_link.link_reg_write(`ULPI_REG_OTG_CTRL, 8'h06);            // DpPulldown, DmPulldown
        u_link.link_reg_write(`ULPI_REG_FUNC_CTRL, 8'h41);           // FS, TermSelect 0
        u_link.link_idle(4);
        check(dp_pulldown_en === 1'b1 && dm_pulldown_en === 1'b1 && dp_pullup_en === 1'b0,
              "4. host: DP / DM pull-downs, no pull-up");

        // ---- 5. status wiring ---------------------------------------------------------
        rxdp_a = 1'b1; rxdm_a = 1'b0; rxrcv_a = 1'b1;
        u_link.link_idle(20);
        u_link.link_reg_read(`ULPI_REG_DEBUG, rd);     check(rd[1:0] == 2'b01, "5. LineState J from rxdp_a");
        rxdp_a = 1'b0; rxdm_a = 1'b1; rxrcv_a = 1'b0;
        u_link.link_idle(20);
        u_link.link_reg_read(`ULPI_REG_DEBUG, rd);     check(rd[1:0] == 2'b10, "5. LineState K from rxdm_a");
        rxdp_a = 1'b0; rxdm_a = 1'b0;
        u_link.link_idle(20);
        u_link.link_reg_read(`ULPI_REG_DEBUG, rd);     check(rd[1:0] == 2'b00, "5. LineState SE0");
        u_link.link_reg_read(`ULPI_REG_INT_STATUS, rd);
        check(rd[4:0] == 5'b01000, "5. Interrupt Status: SessEnd only");
        a_vbus_vld_a = 1'b1; sess_vld_a = 1'b1; sess_end_a = 1'b0; id_gnd_a = 1'b1;
        u_link.link_idle(20);
        u_link.link_reg_read(`ULPI_REG_INT_STATUS, rd);
        check(rd[4:0] == 5'b10110, "5. Interrupt Status: VbusValid, SessValid, IdGnd");
        rxdp_a = 1'b1; rxrcv_a = 1'b1;                                 // FS idle J for the TX test
        u_link.link_idle(20);

        // ---- 6. TX wiring -------------------------------------------------------------
        u_link.link_reg_write(`ULPI_REG_FUNC_CTRL, 8'h45);           // FS device
        e0 = fs_oe_hi;
        for (i = 0; i < 4; i = i + 1) u_link.tx_buf[i] = 8'h10 + i;
        u_link.link_tx_packet(4'h3, 4);                              // DATA0, 4 bytes
        u_link.link_idle(400);
        check(fs_oe_hi == e0 + 1 && fs_oe === 1'b0, "6. FS packet: one fs_oe burst, ended");
        check(hs_en_hi == 0, "6. no hs_tx_en");

        // ---- 7. RESETB ------------------------------------------------------------------
        e0 = clk_edges;
        resetb = 1'b0; #(200.0); resetb = 1'b1;
        u_link.link_idle(10);
        check(clk_edges > e0 + 10, "7. CLK keeps running through RESETB");
        u_link.link_reg_read(`ULPI_REG_SCRATCH, rd);   check(rd == 8'h00, "7. Scratch reset by RESETB");
        u_link.link_reg_read(6'h3D, rd);               check(rd[5:0] == 6'h15, "7. power state kept");

        // ---- 8. supply loss and power-up again ------------------------------------------
        u_link.link_reg_write(`ULPI_REG_SCRATCH, 8'hC3);
        pwr_good = 1'b0;
        #(500.0);
        check(iso_en === 1'b1 && bias_en === 1'b0, "8. supply loss: iso_en 1, bias off");
        check(PAD_ULPI_DIR === 1'b1, "8. DIR held");
        check(hs_tx_en === 1'b0 && fs_oe === 1'b0 && rx_en_hs === 1'b0, "8. AFE drivers off");
        #(1000.0);
        check(PAD_ULPI_CLK === 1'b0 && pll_en === 1'b0, "8. CLK stopped low, then pll_en off");
        e0 = clk_edges; #(5000.0);
        check(clk_edges == e0, "8. no CLK edge while off");
        pwr_good = 1'b1;
        wait_dir_low(200000.0, ok);
        check(ok, "8. DIR released after the second power-up");
        u_link.link_idle(10);
        u_link.link_check_reg(`ULPI_REG_VENDOR_ID_LOW, 8'h24, 8'hFF);
        u_link.link_reg_read(`ULPI_REG_SCRATCH, rd);   check(rd == 8'h00, "8. Scratch at reset value");
        u_link.link_reg_read(`ULPI_REG_FUNC_CTRL, rd); check(rd == 8'h45, "8. Function Control at reset value");

        $display("%0d checks, %0d Link BFM errors", checks, u_link.err_cnt);
        if (errors == 0 && u_link.err_cnt == 0) $display("TEST PASSED");
        else $display("TEST FAILED: %0d error(s), %0d Link BFM error(s)", errors, u_link.err_cnt);
        $finish;
    end

    initial begin
        #(2_000_000.0);
        $display("TEST FAILED: timeout");
        $finish;
    end
endmodule

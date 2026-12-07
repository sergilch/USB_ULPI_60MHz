//-----------------------------------------------------------------------------
// ams_ulpi_phy.v - complete PHY for system testbenches: ULPI pins <-> AFE pins
//
// Used by both
//   * AFE/ams/tb_ams_mouse.vams / tb_ams_msc.vams (Spectre AMS: the AFE pins
//     go through connect modules into afe_transceiver / afe_receiver /
//     afe_cdr), and
//   * tb_ams_mouse_shadow.v / tb_ams_msc_shadow.v (Icarus: the same pins drive
//     the event-driven models afe_*_bm.v).
// Plain Verilog-2005, no AMS constructs.  Testbench wrapper, not RTL.
//
// Since WORK_PLAN 8.1 (2026-12-07) this is a thin wrapper around the
// synthesizable top usb_phy_ulpi_digital (before: the same wiring written out
// here).  It adds only what the testbenches have no pins for:
//   * the ULPI pads as delays (below),
//   * REF_DIG: a 24 MHz reference (the clk_bit of the testbenches is an ideal
//     480 MHz clock, so usb_pll_lock_det sees a locked PLL; pll_en is left
//     open, the PLL is not modelled),
//   * supplies good (pwr_good = pg18a = 1; usb_pwr_seq runs from por_n),
//     REFSEL 01 (24 MHz),
//   * VBUS comparators a_vbus_vld = sess_vld = 1, sess_end = 0 (VBUS present),
//     id_gnd = ID_GND (parameter), alt_int = 0.
// The power sequencer releases the core about 75 us after por_n (bias 10 us,
// lock detector 4-5 windows of 10.7 us); until then CLKOUT is stopped and DIR
// is held high, so the Link model starts after it.
//
// ULPI pin timing: the RTL has no delays, so the pads are modelled here with
//   the placeholder values of constraints/usb_phy.sdc: CLK pin = clkout +
//   T_CKO (CKO_FF 0.8 + PAD_OUT 3.0 ns), outputs DIR / NXT / DATA + T_OUT
//   (PAD_OUT), inputs STP / DATA + T_IN (PAD_IN).  With CKO_LEAD = 2 the CLK pin
//   edge comes 0.37 ns before the clk60 edge E0, as in the SDC: a Link that
//   launches on the CLK pin edge with a clock-to-out > 0 is sampled one clk60
//   edge later (hold) and the PHY outputs reach the Link well before its next
//   CLK edge (setup).  With T_CKO = 0 the CLK pin would lead E0 by 4.2 ns and a
//   Link output with TCQ < 4.2 ns would be sampled in the same cycle.
//-----------------------------------------------------------------------------
`timescale 1ns/1ps

module ams_ulpi_phy #(
    parameter      ID_GND = 1'b1,      // ID pin grounded: A-device (host)
    parameter real T_CKO  = 3.8,       // ns, CLKOUT flop + CLK pad (SDC CKO_FF + PAD_OUT)
    parameter real T_OUT  = 3.0,       // ns, output pads (SDC PAD_OUT)
    parameter real T_IN   = 1.0,       // ns, input pads (SDC PAD_IN)
    parameter real T_REF  = 41.666667  // ns, REF_DIG period (24 MHz)
) (
    input  wire       clk_bit,         // 480 MHz PLL clock
    input  wire       por_n,           // power-on reset (clock generator)
    input  wire       resetb,          // ULPI RESETB pin

    // ULPI pins
    output wire       ulpi_clk,
    inout  wire [7:0] ulpi_data,
    output wire       ulpi_dir,
    output wire       ulpi_nxt,
    input  wire       ulpi_stp,

    // terminations
    output wire       dp_pullup_en,
    output wire       dm_pullup_en,
    output wire       hs_term_en,
    output wire       dp_pulldown_en,
    output wire       dm_pulldown_en,
    // HS transmitter
    output wire       hs_tx_p,
    output wire       hs_tx_n,
    output wire       hs_tx_en,
    // FS / LS transmitter
    output wire       fs_oe,
    output wire       fs_dat,
    output wire       fs_se0,
    output wire       fs_ls,
    // HS receiver / CDR control
    output wire       rx_en_hs,
    output wire       cdr_en,
    // from the AFE
    input  wire       clk_rx,
    input  wire       hs_rxd_a,
    input  wire       squelch_a,
    input  wire       disc_a,
    input  wire       rxdp_a,
    input  wire       rxdm_a,
    input  wire       rxrcv_a
);

    // ---------------- reference clock (REF_DIG, 24 MHz) ----------------
    reg ref_clk = 1'b0;
    always #(T_REF / 2.0) ref_clk = ~ref_clk;

    // ---------------- ULPI pads (delays only) ----------------
    wire [7:0] data_out, data_in, ifc_ctrl, otg_ctrl;
    wire       data_oe, dir_c, nxt_c, stp_c, resetb_y, clkout;
    assign #(T_CKO) ulpi_clk = clkout;
    assign #(T_OUT) ulpi_dir = dir_c;
    assign #(T_OUT) ulpi_nxt = nxt_c;
    wire [7:0] data_out_p;
    wire       data_oe_p;
    assign #(T_OUT) data_out_p = data_out;
    assign #(T_OUT) data_oe_p  = data_oe;
    assign ulpi_data = data_oe_p ? data_out_p : 8'bz;
    assign #(T_IN) data_in  = ulpi_data;
    assign #(T_IN) stp_c    = ulpi_stp;
    assign #(T_IN) resetb_y = resetb;

    // ---------------- the PHY ----------------
    wire       bias_en, ldo_en, pll_en, iso_en, refsel_err, ana_lpbk, soft_reset, rx_overrun;
    wire [4:0] fb_div;
    wire [3:0] trim_tx_amp, atb_sel;
    wire [2:0] trim_hs_term, trim_rx_vth, trim_rx_hyst, trim_sq_vth, trim_disc_vth;
    wire [2:0] trim_cdr_icp, trim_pll_icp;
    wire [1:0] trim_cdr_band;

    usb_phy_ulpi_digital u_dig (
        .clk_bit(clk_bit), .ref_clk(ref_clk), .por_n(por_n), .pwr_good(1'b1), .pg18a(1'b1),
        .refsel(2'b01),
        .resetb(resetb_y), .clkout(clkout), .ulpi_data_in(data_in),
        .ulpi_data_out(data_out), .ulpi_data_oe(data_oe), .ulpi_dir(dir_c),
        .ulpi_nxt(nxt_c), .ulpi_stp(stp_c), .ifc_ctrl(ifc_ctrl),
        .bias_en(bias_en), .ldo_en(ldo_en), .pll_en(pll_en), .iso_en(iso_en),
        .fb_div(fb_div), .refsel_err(refsel_err),
        .hs_tx_p(hs_tx_p), .hs_tx_n(hs_tx_n), .hs_tx_en(hs_tx_en),
        .fs_oe(fs_oe), .fs_dat(fs_dat), .fs_se0(fs_se0), .fs_ls(fs_ls),
        .dp_pullup_en(dp_pullup_en), .dm_pullup_en(dm_pullup_en), .hs_term_en(hs_term_en),
        .dp_pulldown_en(dp_pulldown_en), .dm_pulldown_en(dm_pulldown_en),
        .rx_en_hs(rx_en_hs), .cdr_en(cdr_en), .clk_rx(clk_rx), .hs_rxd_a(hs_rxd_a),
        .squelch_a(squelch_a), .disc_a(disc_a),
        .rxdp_a(rxdp_a), .rxdm_a(rxdm_a), .rxrcv_a(rxrcv_a),
        .a_vbus_vld_a(1'b1), .sess_vld_a(1'b1), .sess_end_a(1'b0), .id_gnd_a(ID_GND),
        .alt_int(1'b0), .otg_ctrl(otg_ctrl),
        .trim_tx_amp(trim_tx_amp), .trim_hs_term(trim_hs_term),
        .trim_rx_vth(trim_rx_vth), .trim_rx_hyst(trim_rx_hyst),
        .trim_sq_vth(trim_sq_vth), .trim_disc_vth(trim_disc_vth),
        .trim_cdr_icp(trim_cdr_icp), .trim_cdr_band(trim_cdr_band), .trim_pll_icp(trim_pll_icp),
        .atb_sel(atb_sel), .ana_lpbk(ana_lpbk),
        .soft_reset(soft_reset), .rx_overrun(rx_overrun));
endmodule

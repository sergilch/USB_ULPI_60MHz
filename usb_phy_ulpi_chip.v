//-----------------------------------------------------------------------------
// usb_phy_ulpi_chip.v - chip-level digital top of the PHY: ULPI / RESETB pads
//                       (usb_ulpi_pad_ring) around usb_phy_ulpi_digital
//
// WORK_PLAN 8.1.  The ULPI pins and RESETB go through the X-FAB BBSUD8F cells
// of usb_ulpi_pad_ring (protection pulls from Interface Control bit 7, NAND
// tree); every other port of usb_phy_ulpi_digital (clocks, supplies, AFE pins,
// trims, status) is on-chip and passes straight through.  See
// usb_phy_ulpi_digital for the function, resets and power sequence, and
// usb_ulpi_pad_ring for the pads.  Needs the BBSUD8F model (X-FAB/), so its
// test and synthesis are skipped without it; usb_phy_ulpi_digital is the
// same design without pads.
//
// The RESETB pad output resets the core through the synchronizer in
// usb_phy_ulpi_digital (asynchronous assertion, release on the second clk60
// edge); ifc_ctrl is reset with the core, so the protection pulls are on
// during reset.
//-----------------------------------------------------------------------------
`timescale 1ns/1ps

module usb_phy_ulpi_chip #(
    parameter FS_DIV   = 40,
    parameter LS_DIV   = 320,
    parameter DIV_W    = 9,
    parameter RX_DEPTH = 8,
    parameter HS_ZMIN  = 6,
    parameter CKO_LEAD = 2,
    parameter SQ_FLT   = 1,
    parameter DISC_FLT = 0,
    parameter VB_FLT   = 0,
    parameter BIAS_CYC = 240,
    parameter LOCK_TO  = 4800,
    parameter OFF_CYC  = 24
) (
    // ---------------- chip pins (through BBSUD8F) ----------------
    inout  wire        PAD_ULPI_CLK,
    inout  wire [7:0]  PAD_ULPI_DATA,
    inout  wire        PAD_ULPI_DIR,
    inout  wire        PAD_ULPI_NXT,
    inout  wire        PAD_ULPI_STP,
    inout  wire        PAD_RESETB,

    // ---------------- on-chip: clocks, power-on reset, supplies ----------------
    input  wire        clk_bit,
    input  wire        ref_clk,
    input  wire        por_n,
    input  wire        pwr_good,
    input  wire        pg18a,
    input  wire [1:0]  refsel,

    // ---------------- on-chip: AFE ----------------
    output wire        bias_en,
    output wire        ldo_en,
    output wire        pll_en,
    output wire        iso_en,
    output wire [4:0]  fb_div,
    output wire        refsel_err,
    output wire        hs_tx_p,
    output wire        hs_tx_n,
    output wire        hs_tx_en,
    output wire        fs_oe,
    output wire        fs_dat,
    output wire        fs_se0,
    output wire        fs_ls,
    output wire        dp_pullup_en,
    output wire        dm_pullup_en,
    output wire        hs_term_en,
    output wire        dp_pulldown_en,
    output wire        dm_pulldown_en,
    output wire        rx_en_hs,
    output wire        cdr_en,
    input  wire        clk_rx,
    input  wire        hs_rxd_a,
    input  wire        squelch_a,
    input  wire        disc_a,
    input  wire        rxdp_a,
    input  wire        rxdm_a,
    input  wire        rxrcv_a,
    input  wire        a_vbus_vld_a,
    input  wire        sess_vld_a,
    input  wire        sess_end_a,
    input  wire        id_gnd_a,
    input  wire        alt_int,
    output wire [7:0]  otg_ctrl,
    output wire [3:0]  trim_tx_amp,
    output wire [2:0]  trim_hs_term,
    output wire [2:0]  trim_rx_vth,
    output wire [2:0]  trim_rx_hyst,
    output wire [2:0]  trim_sq_vth,
    output wire [2:0]  trim_disc_vth,
    output wire [2:0]  trim_cdr_icp,
    output wire [1:0]  trim_cdr_band,
    output wire [2:0]  trim_pll_icp,
    output wire [3:0]  atb_sel,
    output wire        ana_lpbk,
    output wire        soft_reset,
    output wire        rx_overrun,

    // ---------------- DFT ----------------
    output wire        nand_tree_out
);

    wire [7:0] ulpi_data_in, ulpi_data_out, ifc_ctrl;
    wire       ulpi_data_oe, ulpi_dir, ulpi_nxt, ulpi_stp, resetb_y, clkout;

    usb_ulpi_pad_ring u_ring (
        .PAD_ULPI_CLK(PAD_ULPI_CLK), .PAD_ULPI_DATA(PAD_ULPI_DATA), .PAD_ULPI_DIR(PAD_ULPI_DIR),
        .PAD_ULPI_NXT(PAD_ULPI_NXT), .PAD_ULPI_STP(PAD_ULPI_STP), .PAD_RESETB(PAD_RESETB),
        .clkout(clkout), .ulpi_data_out(ulpi_data_out), .ulpi_data_oe(ulpi_data_oe),
        .ulpi_data_in(ulpi_data_in), .ulpi_dir(ulpi_dir), .ulpi_nxt(ulpi_nxt),
        .ulpi_stp(ulpi_stp), .resetb(resetb_y), .protect_dis(ifc_ctrl[7]),
        .nand_tree_out(nand_tree_out));

    usb_phy_ulpi_digital #(
        .FS_DIV(FS_DIV), .LS_DIV(LS_DIV), .DIV_W(DIV_W), .RX_DEPTH(RX_DEPTH), .HS_ZMIN(HS_ZMIN),
        .CKO_LEAD(CKO_LEAD), .SQ_FLT(SQ_FLT), .DISC_FLT(DISC_FLT), .VB_FLT(VB_FLT),
        .BIAS_CYC(BIAS_CYC), .LOCK_TO(LOCK_TO), .OFF_CYC(OFF_CYC)
    ) u_dig (
        .clk_bit(clk_bit), .ref_clk(ref_clk), .por_n(por_n), .pwr_good(pwr_good), .pg18a(pg18a),
        .refsel(refsel),
        .resetb(resetb_y), .clkout(clkout), .ulpi_data_in(ulpi_data_in),
        .ulpi_data_out(ulpi_data_out), .ulpi_data_oe(ulpi_data_oe), .ulpi_dir(ulpi_dir),
        .ulpi_nxt(ulpi_nxt), .ulpi_stp(ulpi_stp), .ifc_ctrl(ifc_ctrl),
        .bias_en(bias_en), .ldo_en(ldo_en), .pll_en(pll_en), .iso_en(iso_en),
        .fb_div(fb_div), .refsel_err(refsel_err),
        .hs_tx_p(hs_tx_p), .hs_tx_n(hs_tx_n), .hs_tx_en(hs_tx_en),
        .fs_oe(fs_oe), .fs_dat(fs_dat), .fs_se0(fs_se0), .fs_ls(fs_ls),
        .dp_pullup_en(dp_pullup_en), .dm_pullup_en(dm_pullup_en), .hs_term_en(hs_term_en),
        .dp_pulldown_en(dp_pulldown_en), .dm_pulldown_en(dm_pulldown_en),
        .rx_en_hs(rx_en_hs), .cdr_en(cdr_en), .clk_rx(clk_rx), .hs_rxd_a(hs_rxd_a),
        .squelch_a(squelch_a), .disc_a(disc_a),
        .rxdp_a(rxdp_a), .rxdm_a(rxdm_a), .rxrcv_a(rxrcv_a),
        .a_vbus_vld_a(a_vbus_vld_a), .sess_vld_a(sess_vld_a), .sess_end_a(sess_end_a),
        .id_gnd_a(id_gnd_a), .alt_int(alt_int), .otg_ctrl(otg_ctrl),
        .trim_tx_amp(trim_tx_amp), .trim_hs_term(trim_hs_term),
        .trim_rx_vth(trim_rx_vth), .trim_rx_hyst(trim_rx_hyst),
        .trim_sq_vth(trim_sq_vth), .trim_disc_vth(trim_disc_vth),
        .trim_cdr_icp(trim_cdr_icp), .trim_cdr_band(trim_cdr_band), .trim_pll_icp(trim_pll_icp),
        .atb_sel(atb_sel), .ana_lpbk(ana_lpbk),
        .soft_reset(soft_reset), .rx_overrun(rx_overrun));

endmodule

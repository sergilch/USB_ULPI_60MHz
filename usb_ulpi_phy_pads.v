//-----------------------------------------------------------------------------
// usb_ulpi_phy_pads.v
//
// Pad wrapper of the ULPI register-level core: usb_ulpi_phy_top with its ULPI pins and
// the external reset taken through the pad cells of usb_ulpi_pad_ring (X-FAB xh018
// BBSUD8F, protection pulls, NAND tree; their description is in that file).  Every
// other port of usb_ulpi_phy_top (RX datapath, comparators, line state, transmitter,
// configuration, termination enables, trims / test controls, power control and status)
// passes straight through.
//
// Since WORK_PLAN 8.1 this is a test top only (tb_usb_ulpi_phy_pads: register access
// through the pads with the status inputs driven directly).  The chip top is
// usb_phy_ulpi_chip: the same pad ring around usb_phy_ulpi_digital, which contains
// the RX datapath, line state, clock generator, power sequencer and AFE interface.
//
//   chip pins            usb_ulpi_pad_ring           core side
//   PAD_ULPI_CLK   <----                              clkout (CLKOUT, usb_clk_gen)
//   PAD_ULPI_DATA  <--->                              usb_ulpi_phy_top ulpi_data_*
//   PAD_ULPI_DIR   <----                              ulpi_dir
//   PAD_ULPI_NXT   <----                              ulpi_nxt
//   PAD_ULPI_STP   ---->                              ulpi_stp
//   PAD_RESETB     ---->                              reset synchronizer -> core_rst_n
//
// Reset
//   PAD_RESETB is active low.  It resets the core asynchronously and is released
//   synchronously to the core clock clk60 through two flip-flops, i.e. on the second
//   clk60 rising edge after the pin (Plan_60MHz.md P2; before: two clk_bit edges).
//   Since P6 the core has no clk_bit part left.  core_rst_n is exported for the blocks
//   that will sit next to usb_ulpi_phy_top (RX datapath, line state, status sync).
//   bit_rst_n (Plan_60MHz.md P7) is the reset of the clk_bit-only islands (usb_tx_piso):
//   core_rst_n through a second 2-FF synchronizer on clk_bit, so it is asserted with
//   it (asynchronously) and released on the second clk_bit edge after it, i.e.
//   2 clk_bit cycles after the core.  A reset released by a clk60 flop would reach the
//   island flops one clk_bit cycle later (recovery 2.08 ns, not the 4-cycle boundary
//   multicycle).  Mixed blocks (clk60 + a small island: line state, status sync, RX
//   datapath sampler) take core_rst_n; their island flops leave reset with inputs that
//   equal their reset values.  The CDR island has its own synchronizer in
//   usb_rx_hs_sipo.  ifc_ctrl is reset with the core, so the protection pulls are on
//   during reset.
//
// Register file: there is exactly one, usb_ulpi_reg_file inside usb_ulpi_phy_top
//   (u_core.u_rf); this wrapper adds no register storage of its own.
//
// Clocking: as usb_ulpi_phy_top (Plan_60MHz.md P2, P6): the core on clk60 only;
//   the TX line leaves as vectors (txd_v / tx_en_v / tx_se0_v) for usb_afe_tx_if8.
//   clkout (CLKOUT, from usb_clk_gen) is only passed to the CLK pad; it rises
//   CKO_LEAD clk_bit cycles (default 2, Plan_60MHz.md P9 / K2) before the
//   clk60 edge on which the core samples and launches, so that with the pad
//   delays the CLK pin edge lands close to that clk60 edge (SDC delta).
//-----------------------------------------------------------------------------
`timescale 1ns/1ps

module usb_ulpi_phy_pads #(
    parameter FS_DIV   = 40,
    parameter LS_DIV   = 320,
    parameter DIV_W    = 9,
    parameter RX_DEPTH = 8
) (
    // ---------------- chip pins (through BBSUD8F) ----------------
    inout  wire        PAD_ULPI_CLK,
    inout  wire [7:0]  PAD_ULPI_DATA,
    inout  wire        PAD_ULPI_DIR,
    inout  wire        PAD_ULPI_NXT,
    inout  wire        PAD_ULPI_STP,
    inout  wire        PAD_RESETB,

    // ---------------- on-chip side ----------------
    input  wire        clk60,        // core clock (usb_clk_gen)
    input  wire        clk_bit,      // 480 MHz: island reset synchronizer only
    input  wire        clkout,       // CLKOUT (usb_clk_gen), to the CLK pad only
    output wire        core_rst_n,
    output wire        bit_rst_n,    // reset of the clk_bit islands

    // RX datapath
    input  wire        rx_start,
    input  wire        rx_valid,
    input  wire [7:0]  rx_data,
    input  wire        rx_end,
    input  wire        rx_error,

    // line / VBUS / ID status
    input  wire [1:0]  linestate,
    input  wire        host_disc,
    input  wire        a_vbus_vld,
    input  wire        sess_vld,
    input  wire        sess_end,
    input  wire        id_gnd,
    input  wire        alt_int,

    input  wire        dir_hold,

    // power control / status (usb_pwr_seq, usb_pll_lock_det; AFE plan A7)
    input  wire        iso_en,
    input  wire [3:0]  pwr_state,
    input  wire        pll_err,
    input  wire        pll_lock,
    input  wire        lol,

    // configuration (from the Register File)
    output wire [1:0]  xcvrselect,
    output wire        termselect,
    output wire [1:0]  opmode,
    output wire        suspendm,
    output wire        soft_reset,
    output wire [7:0]  ifc_ctrl,
    output wire [7:0]  otg_ctrl,
    output wire [1:0]  cfg_speed,
    output wire        cfg_bypass,

    // transmitter side
    // mode / termination control (AFE pins, DOC/afe_interface_spec.md 3.5)
    output wire        dp_pullup_en,
    output wire        dm_pullup_en,
    output wire        hs_term_en,
    output wire        dp_pulldown_en,
    output wire        dm_pulldown_en,
    output wire        drv_dis,
    output wire        host_mode,

    // trims, test, lock-detector clear (usb_afe_trim_regs, vendor 30h-3Fh)
    output wire        lol_clr,
    output wire [3:0]  trim_tx_amp,
    output wire [2:0]  trim_hs_term,
    output wire [4:0]  trim_tx_lead,
    output wire [2:0]  trim_tx_lag,
    output wire [2:0]  trim_rx_vth,
    output wire [2:0]  trim_rx_hyst,
    output wire [2:0]  trim_sq_vth,
    output wire [2:0]  trim_disc_vth,
    output wire [2:0]  trim_cdr_icp,
    output wire [1:0]  trim_cdr_band,
    output wire [2:0]  trim_pll_icp,
    output wire [2:0]  trim_lock_dly,
    output wire [2:0]  trim_sq_comp,
    output wire [3:0]  atb_sel,
    output wire        ana_lpbk,

    output wire [7:0]  txd_v,        // TX line vectors (bit 0 first)
    output wire [7:0]  tx_en_v,
    output wire [7:0]  tx_se0_v,
    output wire [1:0]  tx_speed,

    output wire        busy,
    output wire        tx_done,
    output wire        tx_underrun,
    output wire        rx_active,
    output wire        rx_err,
    output wire        rx_overrun,

    // DFT
    output wire        nand_tree_out
);

    // ---------------- core <-> pad nets ----------------
    wire [7:0] ulpi_data_in, ulpi_data_out;
    wire       ulpi_data_oe, ulpi_dir, ulpi_nxt, ulpi_stp;
    wire       resetb_y;

    // ---------------- pad cells, protection pulls, NAND tree ----------------
    usb_ulpi_pad_ring u_ring (
        .PAD_ULPI_CLK(PAD_ULPI_CLK), .PAD_ULPI_DATA(PAD_ULPI_DATA), .PAD_ULPI_DIR(PAD_ULPI_DIR),
        .PAD_ULPI_NXT(PAD_ULPI_NXT), .PAD_ULPI_STP(PAD_ULPI_STP), .PAD_RESETB(PAD_RESETB),
        .clkout(clkout), .ulpi_data_out(ulpi_data_out), .ulpi_data_oe(ulpi_data_oe),
        .ulpi_data_in(ulpi_data_in), .ulpi_dir(ulpi_dir), .ulpi_nxt(ulpi_nxt),
        .ulpi_stp(ulpi_stp), .resetb(resetb_y), .protect_dis(ifc_ctrl[7]),
        .nand_tree_out(nand_tree_out));

    // ---------------- reset synchronizer (async assert, sync release) ----------------
    reg [1:0] rst_sync;
    always @(posedge clk60 or negedge resetb_y) begin
        if (!resetb_y) rst_sync <= 2'b00;
        else           rst_sync <= {rst_sync[0], 1'b1};
    end
    assign core_rst_n = rst_sync[1];

    // clk_bit island reset: core_rst_n, released on the second clk_bit edge after it
    reg [1:0] bit_sync;
    always @(posedge clk_bit or negedge core_rst_n) begin
        if (!core_rst_n) bit_sync <= 2'b00;
        else             bit_sync <= {bit_sync[0], 1'b1};
    end
    assign bit_rst_n = bit_sync[1];

    // ---------------- PHY core (with the one and only register file) ----------------
    usb_ulpi_phy_top #(
        .FS_DIV   (FS_DIV),
        .LS_DIV   (LS_DIV),
        .DIV_W    (DIV_W),
        .RX_DEPTH (RX_DEPTH)
    ) u_core (
        .rst_n         (core_rst_n),
        .clk60         (clk60),
        .ulpi_data_in  (ulpi_data_in),
        .ulpi_stp      (ulpi_stp),
        .ulpi_dir      (ulpi_dir),
        .ulpi_nxt      (ulpi_nxt),
        .ulpi_data_out (ulpi_data_out),
        .ulpi_data_oe  (ulpi_data_oe),
        .rx_start      (rx_start),
        .rx_valid      (rx_valid),
        .rx_data       (rx_data),
        .rx_end        (rx_end),
        .rx_error      (rx_error),
        .linestate     (linestate),
        .host_disc     (host_disc),
        .a_vbus_vld    (a_vbus_vld),
        .sess_vld      (sess_vld),
        .sess_end      (sess_end),
        .id_gnd        (id_gnd),
        .alt_int       (alt_int),
        .dir_hold      (dir_hold),
        .iso_en        (iso_en),
        .pwr_state     (pwr_state),
        .pll_err       (pll_err),
        .pll_lock      (pll_lock),
        .lol           (lol),
        .dp_pullup_en  (dp_pullup_en),
        .dm_pullup_en  (dm_pullup_en),
        .hs_term_en    (hs_term_en),
        .dp_pulldown_en(dp_pulldown_en),
        .dm_pulldown_en(dm_pulldown_en),
        .drv_dis       (drv_dis),
        .host_mode     (host_mode),
        .lol_clr       (lol_clr),
        .trim_tx_amp   (trim_tx_amp),
        .trim_hs_term  (trim_hs_term),
        .trim_tx_lead  (trim_tx_lead),
        .trim_tx_lag   (trim_tx_lag),
        .trim_rx_vth   (trim_rx_vth),
        .trim_rx_hyst  (trim_rx_hyst),
        .trim_sq_vth   (trim_sq_vth),
        .trim_disc_vth (trim_disc_vth),
        .trim_cdr_icp  (trim_cdr_icp),
        .trim_cdr_band (trim_cdr_band),
        .trim_pll_icp  (trim_pll_icp),
        .trim_lock_dly (trim_lock_dly),
        .trim_sq_comp  (trim_sq_comp),
        .atb_sel       (atb_sel),
        .ana_lpbk      (ana_lpbk),
        .xcvrselect    (xcvrselect),
        .termselect    (termselect),
        .opmode        (opmode),
        .suspendm      (suspendm),
        .soft_reset    (soft_reset),
        .ifc_ctrl      (ifc_ctrl),
        .otg_ctrl      (otg_ctrl),
        .cfg_speed     (cfg_speed),
        .cfg_bypass    (cfg_bypass),
        .txd_v           (txd_v),
        .tx_en_v         (tx_en_v),
        .tx_se0_v        (tx_se0_v),
        .tx_speed      (tx_speed),
        .busy          (busy),
        .tx_done       (tx_done),
        .tx_underrun   (tx_underrun),
        .rx_active     (rx_active),
        .rx_err        (rx_err),
        .rx_overrun    (rx_overrun)
    );

endmodule

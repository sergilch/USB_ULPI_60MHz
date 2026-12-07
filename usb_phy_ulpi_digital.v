//-----------------------------------------------------------------------------
// usb_phy_ulpi_digital.v - complete digital half of the PHY, without pads:
//                          ULPI (core side) <-> AFE pins
//
// WORK_PLAN 8.1.  Assembles the blocks that were verified standalone into one
// synthesizable top level; the pin names on the AFE side follow
// DOC/afe_interface_spec.md (lower case).  The ULPI pad cells are not in here:
// usb_phy_ulpi_chip puts usb_ulpi_pad_ring (BBSUD8F) around this top, and an
// FPGA build can put its own I/O buffers around it.
//
//   ULPI (core side) <-> usb_ulpi_phy_top (ULPI core, register file, TX byte
//                        path, usb_mode_term_ctrl, usb_afe_trim_regs)
//   TX:  txd_v / tx_en_v / tx_se0_v -> usb_afe_tx_if8 (clk60; TX_LEAD / TX_LAG
//        trims, lead_first = cfg_bypass) -> usb_tx_piso (clk_bit) -> HS / FS / LS
//        driver pins; tx_active -> receiver hold-off, HostDisconnect window
//   HS RX: clk_rx, hs_rxd_a, squelch_a -> usb_afe_rx_if (LOCK_DLY / SQ_COMP
//        trims; RX_EN, CDR_EN) -> usb_rx_datapath -> rx_* -> core
//   FS/LS RX: rxdp_a / rxdm_a / rxrcv_a -> usb_rx_datapath (sampler) -> ls_*
//        -> usb_line_state -> LineState
//   status: squelch_a / disc_a / VBUS / ID comparators -> usb_rx_status_sync
//        -> usb_line_state (LineState, HostDisconnect) and the core (RXCMD)
//   clocks: clk_bit (PLL) -> usb_clk_gen -> clk60, ld, clkout (CLKOUT)
//   power: ref_clk -> usb_pwr_seq (bias_en, ldo_en, pll_en, iso_en; core reset,
//        isolation, DIR hold, AFE enable, CLKOUT gate) and usb_pll_lock_det
//        (pll_lock, lol, fb_div from refsel)
//
// Reset
//   por_n (power-on reset of the clock / power control, asynchronous) resets
//   usb_pwr_seq, usb_pll_lock_det and usb_clk_gen.  The core reset core_rst_n
//   is asserted asynchronously by RESETB (resetb, the pad output) or by the
//   power sequencer (core_rst_n_c: power-up, supply loss) and released on the
//   second clk60 edge after both are high (2-FF synchronizer, as in
//   usb_ulpi_phy_pads).  bit_rst_n, the reset of the clk_bit islands
//   (usb_tx_piso), is core_rst_n through a second 2-FF synchronizer on
//   clk_bit (Plan_60MHz.md P7).  The clk_rx islands have their own
//   synchronizers (usb_afe_rx_if, usb_rx_hs_sipo).
//
// Power / isolation (usb_pwr_seq, DOC/afe_interface_spec.md 5)
//   * iso_en_c clamps the TX pins (usb_tx_piso) and masks the HS RX inputs
//     (usb_afe_rx_if); the status inputs are held by the core reset.
//   * afe_en_c (RUN state) enables HS reception (RX_EN / CDR_EN in HS mode) and
//     the RX datapath; it drops on loss of lock.
//   * dir_hold_c holds ULPI DIR high while there is no valid clock (ULPI 1.1:
//     DIR high until CLKOUT is stable).  The core takes dir_hold only
//     synchronously (usb_ulpi_bus_owner), and while the sequencer keeps the
//     core in reset with clk60 stopped its DIR flop is at its reset value 0;
//     so dir_hold_c is also ORed into the DIR output here, which holds DIR
//     asynchronously (power-up, supply loss, loss of lock).  On release the
//     core's DIR flop, which saw dir_hold too, falls one tick later, so the
//     OR adds no glitch.  A RESETB-only reset still gives DIR = 0 (D9).
//   * pwr_state / pll_err / pll_lock / lol are readable in vendor register 3Dh.
//   * Low power (WORK_PLAN 5.6) is not implemented: susp_req, clk_susp and
//     wake of the sequencer are tied to 0, so the Function Control SuspendM bit
//     does not stop anything yet.
//
// Not in this top yet: OTG / VBUS control (otg_ctrl is exported raw), DFT
//   (the NAND tree is in the pad ring), soft_reset (exported, not acted on).
//
// Parameters: as the blocks (defaults = the verified settings).  SQ_FLT /
//   DISC_FLT / VB_FLT are the usb_rx_status_sync filter lengths, fixed here
//   until a configuration register exists (WORK_PLAN 6.4); VB_FLT = 0 means no
//   VBUS debounce.  REFSEL comes from the refsel pins (strap).
//
// Clocks: clk_bit (480 MHz PLL), clk60 / clkout / ld (generated here), clk_rx
//   (CDR), ref_clk (REF_DIG, 24 MHz).  All in constraints/usb_phy.sdc.
//-----------------------------------------------------------------------------
`timescale 1ns/1ps

module usb_phy_ulpi_digital #(
    parameter FS_DIV   = 40,
    parameter LS_DIV   = 320,
    parameter DIV_W    = 9,
    parameter RX_DEPTH = 8,
    parameter HS_ZMIN  = 6,
    parameter CKO_LEAD = 2,          // must match set CKO_LEAD in constraints/usb_phy.sdc
    parameter SQ_FLT   = 1,          // usb_rx_status_sync filters (ticks)
    parameter DISC_FLT = 0,
    parameter VB_FLT   = 0,
    parameter BIAS_CYC = 240,        // usb_pwr_seq timing (ref_clk cycles)
    parameter LOCK_TO  = 4800,
    parameter OFF_CYC  = 24
) (
    // ---------------- clocks, power-on reset, supplies ----------------
    input  wire        clk_bit,        // CLK_BIT_A, 480 MHz PLL
    input  wire        ref_clk,        // REF_DIG
    input  wire        por_n,          // power-on reset (digital supply)
    input  wire        pwr_good,       // PWR_GOOD (VDD33)
    input  wire        pg18a,          // PG18A (VDD18A)
    input  wire [1:0]  refsel,         // reference select strap

    // ---------------- ULPI, core side of the pads ----------------
    input  wire        resetb,         // RESETB pin (active low)
    output wire        clkout,         // CLKOUT -> CLK pad
    input  wire [7:0]  ulpi_data_in,
    output wire [7:0]  ulpi_data_out,
    output wire        ulpi_data_oe,
    output wire        ulpi_dir,
    output wire        ulpi_nxt,
    input  wire        ulpi_stp,
    output wire [7:0]  ifc_ctrl,       // [7] Interface Protect Disable (pad pulls)

    // ---------------- AFE: power, bias, PLL ----------------
    output wire        bias_en,
    output wire        ldo_en,
    output wire        pll_en,
    output wire        iso_en,
    output wire [4:0]  fb_div,         // PLL feedback divider (from refsel)
    output wire        refsel_err,

    // ---------------- AFE: HS transmitter, FS/LS driver ----------------
    output wire        hs_tx_p,        // TX_IN_P
    output wire        hs_tx_n,        // TX_IN_N
    output wire        hs_tx_en,       // TX_EN
    output wire        fs_oe,
    output wire        fs_dat,
    output wire        fs_se0,
    output wire        fs_ls,

    // ---------------- AFE: terminations ----------------
    output wire        dp_pullup_en,
    output wire        dm_pullup_en,
    output wire        hs_term_en,
    output wire        dp_pulldown_en,
    output wire        dm_pulldown_en,

    // ---------------- AFE: HS receiver, squelch, CDR ----------------
    output wire        rx_en_hs,       // RX_EN
    output wire        cdr_en,         // CDR_EN
    input  wire        clk_rx,         // CLK_RX
    input  wire        hs_rxd_a,       // HS_RXD, 1 = J
    input  wire        squelch_a,      // SQUELCH_A, 1 = no signal
    input  wire        disc_a,         // DISC_A

    // ---------------- AFE: FS/LS receivers ----------------
    input  wire        rxdp_a,
    input  wire        rxdm_a,
    input  wire        rxrcv_a,

    // ---------------- AFE: VBUS / ID comparators, alt interrupt ----------------
    input  wire        a_vbus_vld_a,
    input  wire        sess_vld_a,
    input  wire        sess_end_a,
    input  wire        id_gnd_a,
    input  wire        alt_int,
    output wire [7:0]  otg_ctrl,       // OTG Control register (VBUS / ID control, not implemented)

    // ---------------- AFE: trims, test ----------------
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

    // ---------------- status / debug ----------------
    output wire        soft_reset,     // Function Control Reset pulse (not acted on yet)
    output wire        rx_overrun
);

    localparam [3:0]  SQ_FLT_V   = SQ_FLT;
    localparam [3:0]  DISC_FLT_V = DISC_FLT;
    localparam [15:0] VB_FLT_V   = VB_FLT;

    // ---------------- clocks ----------------
    wire       clk60, ld, clk_on, clk_en_b;
    wire [3:0] phase_j;
    usb_clk_gen #(.CKO_LEAD(CKO_LEAD)) u_clk (
        .clk_bit(clk_bit), .rst_n(por_n), .clk_en(clk_en_b),
        .clk60(clk60), .phase_j(phase_j), .ld(ld), .clkout(clkout), .clk_on(clk_on));

    // ---------------- power sequencer, lock detector ----------------
    wire       pll_lock, lol, lol_clr, pll_err;
    wire       core_rst_n_c, iso_en_c, afe_en_c, dir_hold_c;
    wire [3:0] pwr_state;
    usb_pwr_seq #(.BIAS_CYC(BIAS_CYC), .LOCK_TO(LOCK_TO), .OFF_CYC(OFF_CYC)) u_seq (
        .ref_clk(ref_clk), .clk_bit(clk_bit), .clk60(clk60), .por_n(por_n),
        .pwr_good(pwr_good), .pg18a(pg18a), .pll_lock(pll_lock), .clk_on(clk_on),
        .susp_req(1'b0), .clk_susp(1'b0), .wake(1'b0),
        .bias_en(bias_en), .ldo_en(ldo_en), .pll_en(pll_en), .iso_en(iso_en),
        .core_rst_n_c(core_rst_n_c), .iso_en_c(iso_en_c), .afe_en_c(afe_en_c),
        .dir_hold_c(dir_hold_c), .clk_en_b(clk_en_b), .state(pwr_state), .pll_err(pll_err));

    usb_pll_lock_det u_lock (
        .clk_bit(clk_bit), .clk60(clk60), .ld(ld), .ref_clk(ref_clk), .rst_n(por_n),
        .pll_en(pll_en), .refsel(refsel), .lol_clr(lol_clr),
        .pll_lock(pll_lock), .lol(lol), .fb_div(fb_div), .refsel_err(refsel_err));

    // ---------------- resets ----------------
    wire      rst_req_n = resetb & core_rst_n_c;
    reg [1:0] rst_sync;
    always @(posedge clk60 or negedge rst_req_n) begin
        if (!rst_req_n) rst_sync <= 2'b00;
        else            rst_sync <= {rst_sync[0], 1'b1};
    end
    wire core_rst_n = rst_sync[1];

    reg [1:0] bit_sync;
    always @(posedge clk_bit or negedge core_rst_n) begin
        if (!core_rst_n) bit_sync <= 2'b00;
        else             bit_sync <= {bit_sync[0], 1'b1};
    end
    wire bit_rst_n = bit_sync[1];

    // ---------------- ULPI core, registers, mode / termination control ----------------
    wire       r_start, r_valid, r_end, r_error;
    wire [7:0] r_data;
    wire [1:0] linestate;
    wire       host_disc;
    wire       s_sq, s_disc, s_avv, s_sv, s_se, s_id;
    wire [1:0] xcvrselect, opmode, cfg_speed, tx_speed;
    wire       termselect, suspendm, cfg_bypass, drv_dis, host_mode;
    wire [7:0] txd_v, tx_en_v, tx_se0_v;
    wire [4:0] trim_tx_lead;
    wire [2:0] trim_tx_lag, trim_lock_dly, trim_sq_comp;
    wire       busy, tx_done, tx_underrun, rx_active, rx_err;

    wire       dir_core;
    assign ulpi_dir = dir_core | dir_hold_c;     // asynchronous DIR hold (header)

    usb_ulpi_phy_top #(
        .FS_DIV(FS_DIV), .LS_DIV(LS_DIV), .DIV_W(DIV_W), .RX_DEPTH(RX_DEPTH)
    ) u_core (
        .rst_n(core_rst_n), .clk60(clk60),
        .ulpi_data_in(ulpi_data_in), .ulpi_stp(ulpi_stp), .ulpi_dir(dir_core), .ulpi_nxt(ulpi_nxt),
        .ulpi_data_out(ulpi_data_out), .ulpi_data_oe(ulpi_data_oe),
        .rx_start(r_start), .rx_valid(r_valid), .rx_data(r_data), .rx_end(r_end), .rx_error(r_error),
        .linestate(linestate), .host_disc(host_disc),
        .a_vbus_vld(s_avv), .sess_vld(s_sv), .sess_end(s_se), .id_gnd(s_id), .alt_int(alt_int),
        .dir_hold(dir_hold_c),
        .iso_en(iso_en_c), .pwr_state(pwr_state), .pll_err(pll_err), .pll_lock(pll_lock), .lol(lol),
        .xcvrselect(xcvrselect), .termselect(termselect), .opmode(opmode), .suspendm(suspendm),
        .soft_reset(soft_reset), .ifc_ctrl(ifc_ctrl), .otg_ctrl(otg_ctrl),
        .cfg_speed(cfg_speed), .cfg_bypass(cfg_bypass),
        .dp_pullup_en(dp_pullup_en), .dm_pullup_en(dm_pullup_en), .hs_term_en(hs_term_en),
        .dp_pulldown_en(dp_pulldown_en), .dm_pulldown_en(dm_pulldown_en),
        .drv_dis(drv_dis), .host_mode(host_mode),
        .lol_clr(lol_clr), .trim_tx_amp(trim_tx_amp), .trim_hs_term(trim_hs_term),
        .trim_tx_lead(trim_tx_lead), .trim_tx_lag(trim_tx_lag),
        .trim_rx_vth(trim_rx_vth), .trim_rx_hyst(trim_rx_hyst),
        .trim_sq_vth(trim_sq_vth), .trim_disc_vth(trim_disc_vth),
        .trim_cdr_icp(trim_cdr_icp), .trim_cdr_band(trim_cdr_band), .trim_pll_icp(trim_pll_icp),
        .trim_lock_dly(trim_lock_dly), .trim_sq_comp(trim_sq_comp),
        .atb_sel(atb_sel), .ana_lpbk(ana_lpbk),
        .txd_v(txd_v), .tx_en_v(tx_en_v), .tx_se0_v(tx_se0_v), .tx_speed(tx_speed),
        .busy(busy), .tx_done(tx_done), .tx_underrun(tx_underrun),
        .rx_active(rx_active), .rx_err(rx_err), .rx_overrun(rx_overrun));

    // ---------------- TX: line vectors -> pins ----------------
    wire [7:0] tx_pp, tx_phen, tx_poe, tx_pdat, tx_pse0, tx_pany;
    wire       tx_pls, tx_pact, tx_act;
    usb_afe_tx_if8 u_afe_tx8 (
        .clk60(clk60), .rst_n(core_rst_n),
        .txd_v(txd_v), .tx_en_v(tx_en_v), .tx_se0_v(tx_se0_v), .tx_speed(tx_speed),
        .tx_lead(trim_tx_lead), .tx_lag(trim_tx_lag), .lead_first(cfg_bypass),
        .hs_p_v(tx_pp), .hs_en_v(tx_phen), .fs_oe_v(tx_poe), .fs_dat_v(tx_pdat), .fs_se0_v(tx_pse0),
        .any_v(tx_pany), .fs_ls_q(tx_pls), .act(tx_pact));
    usb_tx_piso u_piso (
        .clk_bit(clk_bit), .rst_n(bit_rst_n), .ld(ld),
        .hs_p_v(tx_pp), .hs_en_v(tx_phen), .fs_oe_v(tx_poe), .fs_dat_v(tx_pdat), .fs_se0_v(tx_pse0),
        .any_v(tx_pany), .fs_ls_q(tx_pls), .act(tx_pact), .drv_dis(drv_dis), .iso_en(iso_en_c),
        .hs_tx_p(hs_tx_p), .hs_tx_n(hs_tx_n), .hs_tx_en(hs_tx_en),
        .fs_oe(fs_oe), .fs_dat(fs_dat), .fs_se0(fs_se0), .fs_ls(fs_ls), .tx_active(tx_act));

    // ---------------- RX ----------------
    wire hs_rxd, hs_sq, hs_lock;
    usb_afe_rx_if u_afe_rx (
        .clk60(clk60), .rst_n(core_rst_n), .speed(xcvrselect), .rx_en(afe_en_c), .iso_en(iso_en_c),
        .lock_dly(trim_lock_dly), .sq_comp(trim_sq_comp), .rx_en_hs(rx_en_hs), .cdr_en(cdr_en),
        .clk_rx(clk_rx), .hs_rxd_a(hs_rxd_a), .squelch_a(squelch_a),
        .hs_rxd(hs_rxd), .hs_squelch(hs_sq), .hs_cdr_lock(hs_lock));

    usb_rx_status_sync u_ss (
        .clk_bit(clk_bit), .rst_n(core_rst_n), .clk60(clk60), .ld(ld),
        .squelch(squelch_a), .disc(disc_a),
        .a_vbus_vld(a_vbus_vld_a), .sess_vld(sess_vld_a), .sess_end(sess_end_a), .id_gnd(id_gnd_a),
        .sq_flt(SQ_FLT_V), .disc_flt(DISC_FLT_V), .vb_flt(VB_FLT_V),
        .squelch_s(s_sq), .disc_s(s_disc),
        .a_vbus_vld_s(s_avv), .sess_vld_s(s_sv), .sess_end_s(s_se), .id_gnd_s(s_id));

    wire s_dp, s_dm, s_rcv;
    usb_line_state u_ls (
        .clk_bit(clk_bit), .rst_n(core_rst_n), .clk60(clk60), .ld(ld),
        .rxdp_s(s_dp), .rxdm_s(s_dm), .rxrcv_s(s_rcv), .squelch_s(s_sq), .disc_s(s_disc),
        .xcvrselect(xcvrselect), .opmode(opmode), .host_mode(host_mode), .hs_tx_act(tx_act),
        .linestate(linestate), .host_disc(host_disc));

    wire r_busy;
    usb_rx_datapath #(
        .FS_DIV(FS_DIV), .LS_DIV(LS_DIV), .DIV_W(DIV_W), .HS_ZMIN(HS_ZMIN)
    ) u_rx (
        .clk_bit(clk_bit), .rst_n(core_rst_n), .clk60(clk60), .ld(ld), .speed(xcvrselect),
        .rx_en(afe_en_c), .tx_en(tx_act),
        .clk_rx(clk_rx), .hs_rxd(hs_rxd), .hs_squelch(hs_sq), .hs_cdr_lock(hs_lock),
        .rxrcv(rxrcv_a), .rxdp(rxdp_a), .rxdm(rxdm_a),
        .ls_dp(s_dp), .ls_dm(s_dm), .ls_rcv(s_rcv),
        .rx_start(r_start), .rx_valid(r_valid), .rx_data(r_data), .rx_end(r_end),
        .rx_error(r_error), .rx_busy(r_busy));

endmodule

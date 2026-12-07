//=============================================================================
// usb3320_phy.v -- USB3320 model: behavioural core + line front-end
//   default      : digital front-end (usb_fs_afe_dig), wire nets
//   +define+USB_AMS : Verilog-AMS front-end (usb_fs_afe.vams); dp/dm/vbus are
//                  electrical nets and DrvVbus drives a 5 V Verilog-A source.
// Compile as Verilog-AMS when USB_AMS is defined.
//=============================================================================
`timescale 1ns/1ps
`ifdef USB_AMS
`include "disciplines.vams"
`endif

module usb3320_phy #(
  parameter real    TCQ          = 1.0,
  parameter integer VBUS_DLY_CLK = 600,
  parameter integer DEBOUNCE_CLK = 30,
  parameter integer TX_IPG_CLK   = 20
)(
  output       clk,
  inout  [7:0] data,
  output       dir,
  output       nxt,
  input        stp,
  inout        dp,
  inout        dm,
  output       vbus
);
`ifdef USB_AMS
  electrical dp, dm, vbus;
`endif

  wire tx_dp, tx_dm, tx_oe, rx_dp, rx_dm, rx_diff, pd_dp_en, pd_dm_en, drv_vbus;

  usb3320_phy_core #(.TCQ(TCQ), .VBUS_DLY_CLK(VBUS_DLY_CLK),
                     .DEBOUNCE_CLK(DEBOUNCE_CLK), .TX_IPG_CLK(TX_IPG_CLK)) u_core (
    .clk(clk), .data(data), .dir(dir), .nxt(nxt), .stp(stp),
    .tx_dp(tx_dp), .tx_dm(tx_dm), .tx_oe(tx_oe), .rx_dp(rx_dp), .rx_dm(rx_dm),
    .pd_dp_en(pd_dp_en), .pd_dm_en(pd_dm_en), .drv_vbus(drv_vbus));

`ifdef USB_AMS
  usb_fs_afe u_afe (.dp(dp), .dm(dm), .tx_dp(tx_dp), .tx_dm(tx_dm), .tx_oe(tx_oe),
                    .pu_en(1'b0), .pd_dp_en(pd_dp_en), .pd_dm_en(pd_dm_en),
                    .rx_dp(rx_dp), .rx_dm(rx_dm), .rx_diff(rx_diff));
  electrical c_vb;
  analog V(c_vb) <+ transition(drv_vbus ? 1.0 : 0.0, 0, 100n);
  usb_vbus_src u_vb (.vbus(vbus), .en(c_vb));
`else
  usb_fs_afe_dig u_afe (.dp(dp), .dm(dm), .tx_dp(tx_dp), .tx_dm(tx_dm), .tx_oe(tx_oe),
                        .pu_en(1'b0), .pd_dp_en(pd_dp_en), .pd_dm_en(pd_dm_en),
                        .rx_dp(rx_dp), .rx_dm(rx_dm), .rx_diff(rx_diff));
  assign vbus = drv_vbus;
`endif
endmodule

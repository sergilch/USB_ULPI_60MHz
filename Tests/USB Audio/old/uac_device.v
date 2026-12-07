//=============================================================================
// uac_device.v -- UM2-style USB audio interface: protocol core + line front-end
// (same USB_AMS switch as usb3320_phy.v).  This is the top of the device model.
//=============================================================================
`timescale 1ns/1ps
`ifdef USB_AMS
`include "disciplines.vams"
`endif

module uac_device #(
  parameter [15:0]  VID       = 16'h1397,
  parameter [15:0]  PID       = 16'h0000,
  parameter real    ATTACH_NS = 2000.0,
  parameter integer VERBOSE   = 1
)(
  inout dp,
  inout dm,
  input vbus
);
`ifdef USB_AMS
  electrical dp, dm, vbus;
`endif

  wire tx_dp, tx_dm, tx_oe, rx_dp, rx_dm, rx_diff, pullup_en, vbus_ok;

  uac_dev_core #(.VID(VID), .PID(PID), .ATTACH_NS(ATTACH_NS), .VERBOSE(VERBOSE)) u_core (
    .vbus_ok(vbus_ok), .rx_dp(rx_dp), .rx_dm(rx_dm),
    .tx_dp(tx_dp), .tx_dm(tx_dm), .tx_oe(tx_oe), .pullup_en(pullup_en));

`ifdef USB_AMS
  reg vb_q;
  assign vbus_ok = vb_q;
  always @(above(V(vbus) - 4.0)) vb_q = 1'b1;     // VBUS > 4.0 V
  always @(above(4.0 - V(vbus))) vb_q = 1'b0;
  usb_fs_afe u_afe (.dp(dp), .dm(dm), .tx_dp(tx_dp), .tx_dm(tx_dm), .tx_oe(tx_oe),
                    .pu_en(pullup_en), .pd_dp_en(1'b0), .pd_dm_en(1'b0),
                    .rx_dp(rx_dp), .rx_dm(rx_dm), .rx_diff(rx_diff));
`else
  assign vbus_ok = vbus;
  usb_fs_afe_dig u_afe (.dp(dp), .dm(dm), .tx_dp(tx_dp), .tx_dm(tx_dm), .tx_oe(tx_oe),
                        .pu_en(pullup_en), .pd_dp_en(1'b0), .pd_dm_en(1'b0),
                        .rx_dp(rx_dp), .rx_dm(rx_dm), .rx_diff(rx_diff));
`endif
endmodule

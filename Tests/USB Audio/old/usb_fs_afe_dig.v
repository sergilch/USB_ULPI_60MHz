//=============================================================================
// usb_fs_afe_dig.v -- pure-digital stand-in for usb_fs_afe.vams
// Same port list.  Line resolution uses Verilog drive strengths:
//   transmitter: strong   | D+ pull-up (1.5k): pull1 | pull-downs (15k): weak0
// so an undriven line with host pull-downs and no device reads SE0, and with the
// device pull-up on D+ it reads J (D+=1, D-=0) -- exactly like the analog case.
// No cable/propagation delay, no edge shaping.
//=============================================================================
`timescale 1ns/1ps
module usb_fs_afe_dig (dp, dm, tx_dp, tx_dm, tx_oe, pu_en, pd_dp_en, pd_dm_en,
                       rx_dp, rx_dm, rx_diff);
  inout  dp, dm;
  input  tx_dp, tx_dm, tx_oe, pu_en, pd_dp_en, pd_dm_en;
  output rx_dp, rx_dm, rx_diff;

  assign dp = tx_oe ? tx_dp : 1'bz;
  assign dm = tx_oe ? tx_dm : 1'bz;
  assign (pull1, highz0) dp = pu_en    ? 1'b1 : 1'bz;
  assign (highz1, weak0) dp = pd_dp_en ? 1'b0 : 1'bz;
  assign (highz1, weak0) dm = pd_dm_en ? 1'b0 : 1'bz;

  assign rx_dp   = dp;
  assign rx_dm   = dm;
  assign rx_diff = dp & ~dm;
endmodule

//=============================================================================
// usb3320_phy_core.v
//
// Behavioural, cycle-based model of a USB3320-style ULPI PHY operating as a
// FULL-SPEED HOST transceiver.  It is the DUT of ulpi_link_bfm
// (ulpi_tb_template.v) and, on its USB side, exposes *logic-level* line
// signals which are turned into real D+/D- waveforms either by
//   - usb_fs_afe_dig.v  (pure digital, strength-resolved nets), or
//   - usb_fs_afe.vams   (Verilog-AMS wrapper around Verilog-A analog blocks).
//
// ULPI side (60 MHz, 8-bit SDR, PHY drives clk)
//   * immediate + extended register read/write (template-compatible timing)
//   * USB transmit : TXCMD(pid) + data bytes + STP
//       - PHY adds SYNC, PID check nibble, NRZI, bit stuffing, EOP
//       - TXCMD NOPID in OpMode 00 : SYNC + raw bytes (Link supplies PID)
//       - TXCMD NOPID in OpMode 10 : raw bits, no NRZI/stuffing, bit0->SE0,
//                                    bit1->J  (used for USB bus reset)  [*]
//   * USB receive  : dir=1, turnaround, RXCMD(RxActive), bytes (nxt=1),
//                    RXCMD(RxActive=0), dir=0.  PID byte is delivered first.
//   * RXCMD on LineState / VbusState change while the bus is idle
//
// Modelling assumptions flagged [*] are NOT taken from the USB3320 datasheet;
// verify them against the datasheet before trusting bus-reset behaviour.
//
// Timing: 1 USB full-speed bit = 5 ULPI clocks (60 MHz / 12 Mbit/s).
// All internal state is updated with blocking assignments in ONE clocked block;
// ULPI outputs are delayed by TCQ with continuous-assign delays, so a Link that
// samples at the rising edge never races with this model.
//=============================================================================
`timescale 1ns/1ps
`include "ulpi_defs.vh"

module usb3320_phy_core #(
  parameter real    TCQ          = 1.0,    // clock-to-output delay [ns]
  parameter real    CLK_HALF     = 8.333,  // 60 MHz
  parameter integer NXT_WAIT     = 0,      // wait states before nxt for a TXCMD
  parameter integer TX_IPG_CLK   = 20,     // min. clocks between transmits (4 bits)
  parameter integer VBUS_DLY_CLK = 600,    // DrvVbus -> VbusValid delay (10 us)
  parameter integer DEBOUNCE_CLK = 30      // LineState stable time before RXCMD
)(
  // ---- ULPI -------------------------------------------------------------
  output reg        clk,
  inout      [7:0]  data,
  output            dir,
  output            nxt,
  input             stp,
  // ---- USB line interface (logic level) ----------------------------------
  output            tx_dp,
  output            tx_dm,
  output            tx_oe,
  input             rx_dp,
  input             rx_dm,
  output            pd_dp_en,     // 15k pull-down on D+  (OTG_CTRL[1])
  output            pd_dm_en,     // 15k pull-down on D-  (OTG_CTRL[2])
  output            drv_vbus      // OTG_CTRL[5]
);

  //--------------------------------------------------------------- clock
  initial clk = 1'b0;
  always #(CLK_HALF) clk = ~clk;

  //------------------------------------------------------- ULPI pin drivers
  reg       dir_r, nxt_r, oe_r;
  reg [7:0] pd_r;
  initial begin dir_r = 1'b0; nxt_r = 1'b0; oe_r = 1'b0; pd_r = 8'h00; end
  assign #(TCQ) dir  = dir_r;
  assign #(TCQ) nxt  = nxt_r;
  assign #(TCQ) data = oe_r ? pd_r : 8'bz;

  //----------------------------------------------------------- line pins
  reg tx_dp_r, tx_dm_r, tx_oe_r, pd_dp_r, pd_dm_r, drv_vbus_r;
  initial begin
    tx_dp_r = 1'b0; tx_dm_r = 1'b0; tx_oe_r = 1'b0;
    pd_dp_r = 1'b1; pd_dm_r = 1'b1; drv_vbus_r = 1'b0;
  end
  assign tx_dp    = tx_dp_r;
  assign tx_dm    = tx_dm_r;
  assign tx_oe    = tx_oe_r;
  assign pd_dp_en = pd_dp_r;
  assign pd_dm_en = pd_dm_r;
  assign drv_vbus = drv_vbus_r;

  //------------------------------------------------------- register files
  reg [7:0] regf  [0:63];
  reg [7:0] eregf [0:255];
  integer   k_init;
  initial begin
    for (k_init = 0; k_init < 64;  k_init = k_init + 1) regf[k_init]  = 8'h00;
    for (k_init = 0; k_init < 256; k_init = k_init + 1) eregf[k_init] = 8'h00;
    regf[6'h00] = 8'h24;  regf[6'h01] = 8'h04;   // Vendor ID  0x0424 (SMSC/Microchip)
    regf[6'h02] = 8'h07;  regf[6'h03] = 8'h00;   // Product ID 0x0007 (USB3320) -- verify
    regf[6'h04] = 8'h41;                         // FuncCtrl reset: SuspendM=1, FS xcvr
    regf[6'h0A] = 8'h06;                         // OTGCtrl  reset: both pull-downs on
  end

  // set/clear alias -> base register
  function [5:0] reg_base(input [5:0] a);
    case (a)
      6'h05, 6'h06: reg_base = 6'h04;
      6'h08, 6'h09: reg_base = 6'h07;
      6'h0B, 6'h0C: reg_base = 6'h0A;
      6'h0E, 6'h0F: reg_base = 6'h0D;
      6'h11, 6'h12: reg_base = 6'h10;
      6'h17, 6'h18: reg_base = 6'h16;
      default:      reg_base = a;
    endcase
  endfunction
  function reg_is_set(input [5:0] a);
    reg_is_set = (a == 6'h05) || (a == 6'h08) || (a == 6'h0B) ||
                 (a == 6'h0E) || (a == 6'h11) || (a == 6'h17);
  endfunction
  function reg_is_clr(input [5:0] a);
    reg_is_clr = (a == 6'h06) || (a == 6'h09) || (a == 6'h0C) ||
                 (a == 6'h0F) || (a == 6'h12) || (a == 6'h18);
  endfunction

  task reg_apply(input [5:0] a, input [7:0] v);
    reg [5:0] b;
    begin
      b = reg_base(a);
      if (b <= 6'h03 || (b >= 6'h13 && b <= 6'h15)) begin
        $display("[%0t] USB3320: WARNING write to read-only register 0x%02h ignored", $time, a);
      end else begin
        if      (reg_is_set(a)) regf[b] = regf[b] | v;
        else if (reg_is_clr(a)) regf[b] = regf[b] & ~v;
        else                    regf[b] = v;
        $display("[%0t] USB3320: REG WRITE [0x%02h] <= 0x%02h (now 0x%02h)", $time, a, v, regf[b]);
      end
    end
  endtask

  //----------------------------------------------------------- state vars
  localparam [1:0] LS_SE0 = 2'b00, LS_J = 2'b01, LS_K = 2'b10, LS_SE1 = 2'b11;

  // ULPI FSM
  localparam [4:0] U_IDLE = 0,  U_WAIT = 1,  U_ACC = 2,   U_WR_D = 3,  U_WR_STP = 4,
                   U_EW_A = 5,  U_EW_D = 6,  U_ER_A = 7,  U_RD_1 = 8,  U_RD_2 = 9,
                   U_TX = 10,   U_TXWAIT = 11, U_RX_TA = 12, U_RX_RUN = 13,
                   U_RX_END = 14, U_RC_1 = 15, U_RC_2 = 16;
  reg [4:0] ust;
  reg [7:0] cmd, wd, ea, rdv;
  reg       is_ext;
  integer   wcnt, ipg;

  // TX engine
  localparam [2:0] P_SYNC = 0, P_PID = 1, P_DATA = 2, P_EOP = 3, P_END = 4;
  reg        tx_act, line_j, nopid_m, raw_m, stp_seen, hold_valid, underrun;
  reg [2:0]  tphase;
  reg [3:0]  tx_pid;
  reg [7:0]  shreg, hold_data;
  integer    tcnt, bidx, eopc, ones;

  // RX engine
  localparam [2:0] R_IDLE = 0, R_SYNC = 1, R_DATA = 2, R_WAITJ = 3;
  reg [2:0]  rstate;
  reg [1:0]  ls_s, ls_prev, ls_cur, rprev_ls, ls_cand, ls_rep, vb_rep;
  reg        ls_valid, rx_eop, rx_err, err_sent, rxp_req, rc_req;
  reg [7:0]  rsh;
  reg [7:0]  fifo [0:7];
  integer    rph, rones, rbits, f_rd, f_wr, f_cnt, stab;

  // VBUS model
  reg        vbus_valid;
  integer    vb_cnt;

  reg [7:0]  t8;       // scratch for register bit access

  initial begin
    ust = U_IDLE; cmd = 8'h00; wd = 8'h00; ea = 8'h00; rdv = 8'h00; is_ext = 1'b0;
    wcnt = 0; ipg = 0;
    tx_act = 1'b0; line_j = 1'b1; nopid_m = 1'b0; raw_m = 1'b0; stp_seen = 1'b0;
    hold_valid = 1'b0; underrun = 1'b0; tphase = P_SYNC; tx_pid = 4'h0;
    shreg = 8'h00; hold_data = 8'h00; tcnt = 0; bidx = 0; eopc = 0; ones = 0;
    rstate = R_IDLE; ls_s = LS_SE0; ls_prev = LS_SE0; ls_cur = LS_SE0;
    rprev_ls = LS_J; ls_cand = LS_SE0; ls_rep = LS_SE0; vb_rep = 2'b00;
    ls_valid = 1'b0; rx_eop = 1'b0; rx_err = 1'b0; err_sent = 1'b0;
    rxp_req = 1'b0; rc_req = 1'b0; rsh = 8'h00;
    rph = 0; rones = 0; rbits = 0; f_rd = 0; f_wr = 0; f_cnt = 0; stab = 0;
    vbus_valid = 1'b0; vb_cnt = 0; t8 = 8'h00;
  end

  //---------------------------------------------------------- RXCMD builder
  // {alt_int, ID, RxEvent[1:0], VbusState[1:0], LineState[1:0]}
  function [7:0] rxcmd_byte(input [1:0] rxev);
    rxcmd_byte = {1'b0, 1'b0, rxev, (vbus_valid ? 2'b11 : 2'b00), ls_cur};
  endfunction

  //=========================================================== TX engine tasks
  task tx_start(input [3:0] pid);
    begin
      t8       = regf[6'h04];
      raw_m    = (t8[4:3] == 2'b10);
      nopid_m  = (pid == 4'h0);
      tx_pid   = pid;
      tx_act   = 1'b1;  tcnt = 0;  ones = 0;  bidx = 0;  eopc = 0;
      shreg    = 8'h80;                       // SYNC byte, LSB first: 7x0 then 1
      line_j   = 1'b1;
      hold_valid = 1'b0;  stp_seen = 1'b0;  underrun = 1'b0;
      if (raw_m) begin tphase = P_DATA; bidx = 8; end
      else       begin tphase = P_SYNC; end
    end
  endtask

  // Put one bit on the line (NRZI: 0 toggles, 1 holds) and update stuffing count
  task tx_emit(input b);
    begin
      if (raw_m) begin
        tx_dp_r = b;  tx_dm_r = 1'b0;           // 1 -> J, 0 -> SE0   [*]
      end else begin
        if (!b) line_j = ~line_j;
        tx_dp_r = line_j;  tx_dm_r = ~line_j;
      end
      tx_oe_r = 1'b1;
      if (b) ones = ones + 1; else ones = 0;
    end
  endtask

  task tx_next_data;
    begin
      if (hold_valid) begin
        shreg = hold_data;  hold_valid = 1'b0;  tphase = P_DATA;
        if (!stp_seen) nxt_r = 1'b1;            // ask the Link for the next byte
      end else begin
        if (!stp_seen) begin
          underrun = 1'b1;
          $display("[%0t] USB3320: ERROR TX underrun (Link too slow)", $time);
        end
        tphase = raw_m ? P_END : P_EOP;
        eopc   = 0;
      end
    end
  endtask

  task tx_fetch;                                // current byte fully sent
    begin
      bidx = 0;
      if (tphase == P_SYNC && !nopid_m) begin
        shreg = {~tx_pid, tx_pid};  tphase = P_PID;
      end else begin
        tx_next_data;
      end
    end
  endtask

  task tx_tick;                                 // one USB bit time
    begin
      if (!raw_m && (tphase == P_SYNC || tphase == P_PID || tphase == P_DATA) && ones == 6) begin
        tx_emit(1'b0);                          // stuff bit (also before EOP)
      end else begin
        if ((tphase == P_SYNC || tphase == P_PID || tphase == P_DATA) && bidx == 8) tx_fetch;
        case (tphase)
          P_EOP: begin
            case (eopc)
              0, 1:    begin tx_dp_r = 1'b0; tx_dm_r = 1'b0; tx_oe_r = 1'b1; end  // SE0 x2
              2:       begin tx_dp_r = 1'b1; tx_dm_r = 1'b0; end                  // J x1
              default: begin tx_oe_r = 1'b0; tx_act = 1'b0; ipg = TX_IPG_CLK; end
            endcase
            eopc = eopc + 1;
          end
          P_END: begin tx_oe_r = 1'b0; tx_act = 1'b0; ipg = TX_IPG_CLK; end
          default: begin tx_emit(shreg[bidx]); bidx = bidx + 1; end
        endcase
      end
    end
  endtask

  //=========================================================== RX engine task
  // Called at the centre of every received bit.
  task rx_sample;
    reg b;
    begin
      if (ls_s == LS_SE0) begin                 // EOP (or reset): packet over
        if (rstate == R_DATA) rx_eop = 1'b1;
        rstate = R_WAITJ;
      end else if (ls_s == LS_SE1) begin
        rx_err = 1'b1;
      end else begin
        b = (ls_s == rprev_ls);                 // NRZI decode: no change = 1
        rprev_ls = ls_s;
        if (rones == 6) begin                   // stuffed bit: must be 0, dropped
          if (b) rx_err = 1'b1;
          rones = 0;
        end else begin
          if (b) rones = rones + 1; else rones = 0;
          if (rstate == R_SYNC) begin
            if (b) begin                        // end of SYNC
              rstate = R_DATA;  rbits = 0;  rxp_req = 1'b1;
            end
          end else begin
            rsh = {b, rsh[7:1]};  rbits = rbits + 1;
            if (rbits == 8) begin
              fifo[f_wr] = rsh;  f_wr = (f_wr + 1) % 8;  f_cnt = f_cnt + 1;  rbits = 0;
            end
          end
        end
      end
    end
  endtask

  //=========================================================== main clocked block
  always @(posedge clk) begin : core
    reg cmd_valid;

    //---- sample the line ---------------------------------------------------
    ls_s     = {rx_dm, rx_dp};
    ls_valid = ((^ls_s) !== 1'bx);
    if (ls_valid) ls_cur = ls_s;

    //---- static decodes of control registers -------------------------------
    t8 = regf[6'h0A];
    pd_dp_r = t8[1];  pd_dm_r = t8[2];  drv_vbus_r = t8[5];

    //---- VBUS model (DrvVbus -> VbusValid after VBUS_DLY_CLK) ----------------
    if (drv_vbus_r) begin
      if (!vbus_valid) begin
        vb_cnt = vb_cnt + 1;
        if (vb_cnt >= VBUS_DLY_CLK) vbus_valid = 1'b1;
      end
    end else begin
      vb_cnt = 0;  vbus_valid = 1'b0;
    end
    // USB_INT_STATUS: [4]=IdGnd [3]=SessEnd [2]=SessValid [1]=VbusValid [0]=HostDisconnect
    regf[6'h13] = {3'b000, 1'b1, ~vbus_valid, vbus_valid, vbus_valid, (ls_rep == LS_SE0)};

    //==== [1] RX engine (bus -> FIFO) ========================================
    if (tx_oe_r) begin
      rstate = R_IDLE;  stab = 0;               // ignore our own transmission
    end else begin
      case (rstate)
        R_IDLE: begin
          if (ls_valid && ls_s == LS_K) begin   // start of packet
            rstate = R_SYNC;  rph = 0;  rprev_ls = LS_J;  rones = 0;  rbits = 0;
            rx_err = 1'b0;  rx_eop = 1'b0;  err_sent = 1'b0;
            f_rd = 0;  f_wr = 0;  f_cnt = 0;
          end else if (ls_valid) begin          // idle: track LineState changes
            if (ls_s == ls_cand) begin
              if (stab < 100000) stab = stab + 1;
            end else begin
              ls_cand = ls_s;  stab = 0;
            end
            if (stab == DEBOUNCE_CLK && ls_cand != ls_rep) begin
              ls_rep = ls_cand;  rc_req = 1'b1;
            end
          end
          if (vb_rep != (vbus_valid ? 2'b11 : 2'b00)) begin
            vb_rep = vbus_valid ? 2'b11 : 2'b00;  rc_req = 1'b1;
          end
        end
        R_SYNC, R_DATA: begin
          if (ls_valid) begin
            if (ls_s != ls_prev) rph = 0;       // edge: re-align bit phase
            else if (rph == 4)   rph = 0;
            else                 rph = rph + 1;
            if (rph == 2) rx_sample;            // sample ~2.5 clocks after the edge
          end
        end
        R_WAITJ: begin
          if (ls_valid && ls_s == LS_J) begin
            rstate = R_IDLE;  stab = 0;  ls_cand = LS_J;
          end
        end
        default: rstate = R_IDLE;
      endcase
    end
    if (ls_valid) ls_prev = ls_s;

    //==== [2] ULPI FSM =========================================================
    case (ust)
      U_IDLE: begin
        cmd_valid = (!dir_r) && (data[7:6] != 2'b00) && ((^data) !== 1'bx) && !stp;
        if (cmd_valid) begin
          cmd = data;
          if (NXT_WAIT > 0) begin wcnt = NXT_WAIT; ust = U_WAIT; end
          else              begin nxt_r = 1'b1;     ust = U_ACC;  end
        end else if (rxp_req) begin
          rxp_req = 1'b0;  dir_r = 1'b1;  nxt_r = 1'b0;  oe_r = 1'b0;  ust = U_RX_TA;
        end else if (rc_req) begin
          rc_req = 1'b0;   dir_r = 1'b1;  nxt_r = 1'b0;  oe_r = 1'b0;  ust = U_RC_1;
        end
      end

      U_WAIT: begin
        wcnt = wcnt - 1;
        if (wcnt <= 0) begin nxt_r = 1'b1; ust = U_ACC; end
      end

      U_ACC: begin                              // TXCMD accepted at this edge
        case (cmd[7:6])
          2'b01: begin tx_start(cmd[3:0]); ust = U_TX; end        // nxt stays 1
          2'b10: begin ust = (cmd[5:0] == 6'h2F) ? U_EW_A : U_WR_D; end
          2'b11: begin
            if (cmd[5:0] == 6'h2F) ust = U_ER_A;
            else begin
              rdv = regf[reg_base(cmd[5:0])];
              nxt_r = 1'b0;  dir_r = 1'b1;  ust = U_RD_1;
              $display("[%0t] USB3320: REG READ  [0x%02h] => 0x%02h", $time, cmd[5:0], rdv);
            end
          end
          default: ust = U_IDLE;
        endcase
      end

      U_WR_D:  begin wd = data; nxt_r = 1'b0; is_ext = 1'b0; ust = U_WR_STP; end
      U_EW_A:  begin ea = data;               ust = U_EW_D; end
      U_EW_D:  begin wd = data; nxt_r = 1'b0; is_ext = 1'b1; ust = U_WR_STP; end
      U_WR_STP: begin
        if (stp !== 1'b1)
          $display("[%0t] USB3320: ERROR expected STP after register write", $time);
        if (is_ext) begin
          eregf[ea] = wd;
          $display("[%0t] USB3320: EXT REG WRITE [0x%02h] <= 0x%02h", $time, ea, wd);
        end else reg_apply(cmd[5:0], wd);
        ust = U_IDLE;
      end
      U_ER_A: begin
        ea = data;  rdv = eregf[ea];  nxt_r = 1'b0;  dir_r = 1'b1;  ust = U_RD_1;
        $display("[%0t] USB3320: EXT REG READ  [0x%02h] => 0x%02h", $time, ea, rdv);
      end
      U_RD_1: begin pd_r = rdv; oe_r = 1'b1; ust = U_RD_2; end    // data cycle
      U_RD_2: begin dir_r = 1'b0; oe_r = 1'b0; ust = U_IDLE; end  // turn back

      U_TX: begin                               // accept USB transmit data
        if (stp) begin
          stp_seen = 1'b1;  nxt_r = 1'b0;  ust = U_TXWAIT;
        end else if (nxt_r) begin               // nxt was high during last cycle
          hold_data = data;  hold_valid = 1'b1;  nxt_r = 1'b0;
        end
      end
      U_TXWAIT: begin                           // wait for EOP + inter-packet gap
        if (!tx_act) begin
          if (ipg <= 0) ust = U_IDLE; else ipg = ipg - 1;
        end
      end

      U_RX_TA: begin                            // after turnaround: RXCMD RxActive=1
        pd_r = rxcmd_byte(2'b01);  oe_r = 1'b1;  nxt_r = 1'b0;  ust = U_RX_RUN;
      end
      U_RX_RUN: begin
        if (f_cnt > 0) begin                    // USB data byte (nxt=1)
          pd_r = fifo[f_rd];  f_rd = (f_rd + 1) % 8;  f_cnt = f_cnt - 1;  nxt_r = 1'b1;
        end else if (rx_eop) begin
          if (rx_err && !err_sent) begin        // RxError RXCMD before the end
            pd_r = rxcmd_byte(2'b11);  nxt_r = 1'b0;  err_sent = 1'b1;
          end else begin
            pd_r = rxcmd_byte(2'b00);  nxt_r = 1'b0;  ust = U_RX_END;  // RxActive=0
          end
        end else begin                          // gap: RXCMD keeps RxActive=1
          pd_r = rxcmd_byte(2'b01);  nxt_r = 1'b0;
        end
      end
      U_RX_END: begin dir_r = 1'b0; oe_r = 1'b0; nxt_r = 1'b0; rx_eop = 1'b0; ust = U_IDLE; end

      U_RC_1: begin pd_r = rxcmd_byte(2'b00); oe_r = 1'b1; ust = U_RC_2; end
      U_RC_2: begin
        dir_r = 1'b0;  oe_r = 1'b0;  ust = U_IDLE;
        $display("[%0t] USB3320: RXCMD 0x%02h (LineState=%0b VbusValid=%0b)", $time,
                 pd_r, pd_r[1:0], vbus_valid);
      end
      default: ust = U_IDLE;
    endcase

    //==== [3] TX engine (runs AFTER the FSM so nxt_r semantics stay exact) =====
    if (tx_act) begin
      if (tcnt >= 4) begin tcnt = 0; tx_tick; end
      else           tcnt = tcnt + 1;
    end
  end

endmodule

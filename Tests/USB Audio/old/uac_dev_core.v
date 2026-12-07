//=============================================================================
// uac_dev_core.v
//
// Behavioural USB 1.1/2.0 FULL-SPEED device core modelling an entry-level
// USB Audio Class 1.0 interface in the style of the Behringer U-PHORIA UM2
// (2-in / 2-out, 16-bit, 48 kHz, bus powered).  It is a protocol model: it
// works on logic-level line signals (J = D+ high / D- low, K = opposite,
// SE0 = both low) and uses #-delays for the 12 Mbit/s bit timing.
//
// IMPORTANT -- the descriptors are REPRESENTATIVE of a UAC1 2x2 interface, not
// a dump of a real UM2.  Replace VID/PID (and edit the ROM builder) with
// the values from `lsusb -v` of your own unit if you need an exact match.
// The default VID is Behringer's (0x1397); the default PID is a placeholder.
//
// Implemented
//   * attach (D+ 1.5k pull-up after VBUS valid), bus-reset detection (SE0>2.5us)
//   * SIE receive: SYNC hunt, NRZI decode, un-stuffing, PID check, CRC5/CRC16
//   * SIE transmit: SYNC, NRZI, stuffing, CRC16, EOP
//   * EP0 control: GET_STATUS, CLEAR/SET_FEATURE, SET_ADDRESS, GET_DESCRIPTOR
//     (device, configuration, string 0..2; device-qualifier -> STALL),
//     GET/SET_CONFIGURATION, GET/SET_INTERFACE
//   * UAC1 class requests: endpoint sampling-frequency SET_CUR/GET_CUR
//     (48 kHz only), feature-unit-2 MUTE SET_CUR/GET_CUR
//   * isochronous IN EP1 (0x81, 192 B/frame counter pattern) and
//     isochronous OUT EP1 (0x01, byte/packet counters)
// Not implemented: HID interface, volume controls, SOF-timed feedback,
// suspend/resume, data-toggle error handling, retry of lost handshakes.
//=============================================================================
`timescale 1ns/1ps
`include "usb_defs.vh"

module uac_dev_core #(
  parameter [15:0]  VID       = 16'h1397,   // Behringer vendor ID
  parameter [15:0]  PID       = 16'h0000,   // PLACEHOLDER -- set to your device's PID
  parameter real    BIT_NS    = 83.3333,    // 12 Mbit/s
  parameter integer RESP_BITS = 3,          // turn-around before a response (bit times)
  parameter real    ATTACH_NS = 2000.0,     // VBUS valid -> pull-up connect delay
  parameter integer VERBOSE   = 1
)(
  input      vbus_ok,
  input      rx_dp,
  input      rx_dm,
  output reg tx_dp,
  output reg tx_dm,
  output reg tx_oe,
  output reg pullup_en
);

`include "usb_crc.vh"

  //------------------------------------------------------------ ROM storage
  reg [7:0] dev_rom [0:17];
  reg [7:0] cfg_rom [0:255];
  reg [7:0] str_rom [0:127];
  integer   cfg_n, sn, str_off0, str_off1, str_off2;

  task cb(input [7:0] b);
    begin cfg_rom[cfg_n] = b; cfg_n = cfg_n + 1; end
  endtask

  // Audio-streaming interface: alt0 (idle) + alt1 (active, 2ch/16bit/48k, 1 iso EP)
  task as_if(input [7:0] ifn, input [7:0] term, input [7:0] epa, input [7:0] epattr);
    begin
      cb(9); cb(4); cb(ifn); cb(0); cb(0); cb(1); cb(2); cb(0); cb(0);          // alt 0
      cb(9); cb(4); cb(ifn); cb(1); cb(1); cb(1); cb(2); cb(0); cb(0);          // alt 1
      cb(7); cb(8'h24); cb(1); cb(term); cb(1); cb(1); cb(0);                 // CS AS_GENERAL, PCM
      cb(11); cb(8'h24); cb(2); cb(1); cb(2); cb(2); cb(16); cb(1);            // FORMAT_TYPE_I
      cb(8'h80); cb(8'hBB); cb(8'h00);                                    //   48000 Hz
      cb(9); cb(5); cb(epa); cb(epattr); cb(8'hC0); cb(8'h00); cb(1); cb(0); cb(0); // iso EP, 192 B
      cb(7); cb(8'h25); cb(1); cb(1); cb(0); cb(0); cb(0);                    // CS EP: sampling-freq ctrl
    end
  endtask

  task s_lang;
    begin
      str_rom[sn] = 4; str_rom[sn+1] = 3; str_rom[sn+2] = 8'h09; str_rom[sn+3] = 8'h04;
      sn = sn + 4;
    end
  endtask

  task s_add(input [8*24-1:0] s, input integer n);
    integer i;
    begin
      str_rom[sn] = 2 + 2*n;  str_rom[sn+1] = 3;
      for (i = 0; i < n; i = i + 1) begin
        str_rom[sn+2+2*i] = s[8*(n-1-i) +: 8];
        str_rom[sn+3+2*i] = 8'h00;
      end
      sn = sn + 2 + 2*n;
    end
  endtask

  integer ac_start;
  initial begin : build_roms
    // ---- device descriptor (18 B) ------------------------------------------
    dev_rom[0]  = 8'h12; dev_rom[1] = 8'h01;          // bLength, DEVICE
    dev_rom[2]  = 8'h00; dev_rom[3] = 8'h02;          // bcdUSB 2.00
    dev_rom[4]  = 8'h00; dev_rom[5] = 8'h00; dev_rom[6] = 8'h00;   // class at interface level
    dev_rom[7]  = 8'h40;                              // bMaxPacketSize0 = 64
    dev_rom[8]  = VID[7:0];  dev_rom[9]  = VID[15:8];
    dev_rom[10] = PID[7:0];  dev_rom[11] = PID[15:8];
    dev_rom[12] = 8'h00; dev_rom[13] = 8'h01;         // bcdDevice 1.00
    dev_rom[14] = 8'h01; dev_rom[15] = 8'h02; dev_rom[16] = 8'h00;  // iMfr, iProd, iSerial
    dev_rom[17] = 8'h01;                              // 1 configuration

    // ---- configuration descriptor ------------------------------------------
    cfg_n = 0;
    cb(9); cb(2); cb(0); cb(0); cb(3); cb(1); cb(0); cb(8'h80); cb(8'hFA);  // wTotalLength patched
    cb(9); cb(4); cb(0); cb(0); cb(0); cb(1); cb(1); cb(0); cb(0);          // IF0: AudioControl
    ac_start = cfg_n;
    cb(8'h0A); cb(8'h24); cb(1); cb(0); cb(1); cb(0); cb(0); cb(2); cb(1); cb(2);   // AC header, IF1+IF2
    cb(12); cb(8'h24); cb(2); cb(1); cb(8'h01); cb(8'h02); cb(0); cb(2); cb(3); cb(0); cb(0); cb(0); // IT1 mic/line
    cb(10); cb(8'h24); cb(6); cb(2); cb(1); cb(1); cb(1); cb(0); cb(0); cb(0);                     // FU2 mute
    cb(9);  cb(8'h24); cb(3); cb(3); cb(8'h01); cb(8'h01); cb(0); cb(2); cb(0);                   // OT3 USB streaming
    cb(12); cb(8'h24); cb(2); cb(4); cb(8'h01); cb(8'h01); cb(0); cb(2); cb(3); cb(0); cb(0); cb(0); // IT4 USB streaming
    cb(9);  cb(8'h24); cb(3); cb(5); cb(8'h02); cb(8'h03); cb(0); cb(4); cb(0);                   // OT5 headphones
    cfg_rom[ac_start+5] = (cfg_n - ac_start) & 8'hFF;
    cfg_rom[ac_start+6] = ((cfg_n - ac_start) >> 8) & 8'hFF;
    as_if(8'd1, 8'd3, 8'h81, 8'h05);                   // IF1: capture  (EP1 IN,  async iso)
    as_if(8'd2, 8'd4, 8'h01, 8'h09);                   // IF2: playback (EP1 OUT, adaptive iso)
    cfg_rom[2] = cfg_n & 8'hFF;
    cfg_rom[3] = (cfg_n >> 8) & 8'hFF;

    // ---- string descriptors --------------------------------------------------
    sn = 0;
    str_off0 = sn; s_lang;
    str_off1 = sn; s_add("BEHRINGER", 9);
    str_off2 = sn; s_add("UM2 Audio (sim model)", 21);
  end

  //----------------------------------------------------------- device state
  reg  [6:0]  dev_addr, pend_addr;
  reg         addr_pending;
  reg  [7:0]  cfg_val;
  reg         alt1, alt2;                   // streaming interface alt settings
  reg  [23:0] freq_in, freq_out;
  reg         mute;
  integer     frame_no;

  // control-transfer state
  integer     cstage;       // 0 idle, 1 data-IN, 2 data-OUT, 3 status-IN, 4 status-OUT
  reg         c_stall, c_dtog, c_ack_pend, st_ack_pend;
  reg  [7:0]  s_bm, s_req;
  reg  [15:0] s_val, s_idx, s_len;
  reg  [7:0]  ctl_buf [0:255];
  integer     ctl_len, ctl_pos, c_chunk, pend_set;

  // token tracking / statistics
  reg  [3:0]  last_tok, last_ep;
  integer     bus_resets, iso_in_cnt, iso_out_cnt, iso_out_bytes, iso_seq;

  // packet buffers
  reg  [7:0]  rxb [0:255];
  reg  [7:0]  txb [0:255];
  integer     rx_n;
  reg         rx_ok;

  initial begin
    dev_addr = 0; pend_addr = 0; addr_pending = 0; cfg_val = 0; alt1 = 0; alt2 = 0;
    freq_in = 24'd48000; freq_out = 24'd48000; mute = 0; frame_no = 0;
    cstage = 0; c_stall = 0; c_dtog = 1; c_ack_pend = 0; st_ack_pend = 0;
    s_bm = 0; s_req = 0; s_val = 0; s_idx = 0; s_len = 0;
    ctl_len = 0; ctl_pos = 0; c_chunk = 0; pend_set = 0;
    last_tok = 0; last_ep = 0;
    bus_resets = 0; iso_in_cnt = 0; iso_out_cnt = 0; iso_out_bytes = 0; iso_seq = 0;
    rx_n = 0; rx_ok = 0;
    tx_dp = 1'b0; tx_dm = 1'b0; tx_oe = 1'b0; pullup_en = 1'b0;
  end

  //------------------------------------------------------------ attach logic
  initial begin : attach
    forever begin
      wait (vbus_ok === 1'b1);
      #(ATTACH_NS) pullup_en = 1'b1;
      if (VERBOSE) $display("[%0t] UAC-DEV: VBUS valid -> D+ pull-up connected", $time);
      wait (vbus_ok === 1'b0);
      pullup_en = 1'b0;
    end
  end

  //----------------------------------------------------- bus-reset detection
  wire se0 = (rx_dp === 1'b0) && (rx_dm === 1'b0);
  always @(posedge se0) begin : reset_watch
    #2500;                                           // SE0 >= 2.5 us => bus reset
    if (se0 && pullup_en) begin
      dev_addr = 0; addr_pending = 0; cfg_val = 0; alt1 = 0; alt2 = 0;
      cstage = 0; c_stall = 0; last_tok = 0; c_ack_pend = 0; st_ack_pend = 0;
      bus_resets = bus_resets + 1;
      if (VERBOSE) $display("[%0t] UAC-DEV: USB bus reset detected (address -> 0)", $time);
    end
  end

  //=========================================================== SIE: transmit
  reg t_j; integer t_ones;

  task send_bit(input b);
    begin
      if (!b) t_j = ~t_j;                              // NRZI: 0 toggles
      tx_dp = t_j; tx_dm = ~t_j; tx_oe = 1'b1;
      #(BIT_NS);
      if (b) t_ones = t_ones + 1; else t_ones = 0;
      if (t_ones == 6) begin                           // stuff a 0 after six 1s
        t_j = ~t_j; tx_dp = t_j; tx_dm = ~t_j;
        #(BIT_NS);
        t_ones = 0;
      end
    end
  endtask

  task send_byte(input [7:0] d);
    integer i;
    begin for (i = 0; i < 8; i = i + 1) send_bit(d[i]); end
  endtask

  // n payload bytes from txb[], optional CRC16, SYNC/PID/EOP added here
  task send_pkt(input [3:0] pid, input integer n, input with_crc);
    integer i; reg [15:0] cr;
    begin
      t_j = 1'b1; t_ones = 0;
      for (i = 0; i < 7; i = i + 1) send_bit(1'b0);
      send_bit(1'b1);                                  // SYNC = KJKJKJKK
      send_byte({~pid, pid});
      cr = 16'hFFFF;
      for (i = 0; i < n; i = i + 1) begin
        send_byte(txb[i]);
        cr = usb_crc16_byte(cr, txb[i]);
      end
      if (with_crc) begin cr = ~cr; send_byte(cr[7:0]); send_byte(cr[15:8]); end
      tx_dp = 1'b0; tx_dm = 1'b0; #(2.0*BIT_NS);       // EOP: SE0 SE0
      tx_dp = 1'b1; tx_dm = 1'b0; #(BIT_NS);           //      J
      tx_oe = 1'b0;
    end
  endtask

  task tx_hs(input [3:0] pid);
    begin #(RESP_BITS*BIT_NS); send_pkt(pid, 0, 1'b0); end
  endtask
  task tx_data(input [3:0] pid, input integer n);
    begin #(RESP_BITS*BIT_NS); send_pkt(pid, n, 1'b1); end
  endtask

  //============================================================ SIE: receive
  task rx_packet;
    reg prev, cur, b, done, sync_ok, err;
    integer ones, nb;
    reg [7:0] sh;
    begin
      rx_n = 0; rx_ok = 1'b0;
      while (!(rx_dp === 1'b0 && rx_dm === 1'b1)) @(rx_dp or rx_dm);   // wait for K (SOP)
      #(BIT_NS/2.0);                                                    // centre of bit 0
      prev = 1'b1; ones = 0; nb = 0; sync_ok = 1'b0; done = 1'b0; err = 1'b0; sh = 8'h00;
      while (!done) begin
        if (rx_dp === 1'b0 && rx_dm === 1'b0) begin
          done = 1'b1;                                                  // EOP
        end else begin
          cur = rx_dp;  b = (cur === prev);  prev = cur;                // NRZI decode
          if (ones == 6) begin
            if (b) err = 1'b1;                                          // stuff error
            ones = 0;
          end else begin
            if (b) ones = ones + 1; else ones = 0;
            if (!sync_ok) begin
              if (b) sync_ok = 1'b1;                                    // end of SYNC
            end else begin
              sh = {b, sh[7:1]};  nb = nb + 1;
              if (nb == 8) begin
                if (rx_n < 256) rxb[rx_n] = sh;
                rx_n = rx_n + 1;  nb = 0;
              end
            end
          end
          #(BIT_NS);
        end
      end
      while (!(rx_dp === 1'b1 && rx_dm === 1'b0)) @(rx_dp or rx_dm);   // wait for idle (J)
      rx_ok = sync_ok && !err && (nb == 0) && (rx_n >= 1) && (rxb[0][7:4] == ~rxb[0][3:0]);
    end
  endtask

  // CRC16 of the DATA packet in rxb[]: payload = rxb[1..rx_n-3]
  function data_crc_ok(input integer dummy);
    integer i; reg [15:0] cr;
    begin
      data_crc_ok = 1'b0;
      if (rx_n >= 3) begin
        cr = 16'hFFFF;
        for (i = 1; i < rx_n - 2; i = i + 1) cr = usb_crc16_byte(cr, rxb[i]);
        cr = ~cr;
        data_crc_ok = (rxb[rx_n-2] == cr[7:0]) && (rxb[rx_n-1] == cr[15:8]);
      end
    end
  endfunction

  //========================================================= control requests
  task get_descriptor;
    integer i;
    begin
      case (s_val[15:8])
        8'h01: begin for (i = 0; i < 18; i = i + 1) ctl_buf[i] = dev_rom[i]; ctl_len = 18; end
        8'h02: begin
          if (s_val[7:0] == 8'h00) begin
            for (i = 0; i < cfg_n; i = i + 1) ctl_buf[i] = cfg_rom[i];
            ctl_len = cfg_n;
          end else c_stall = 1'b1;
        end
        8'h03: begin
          case (s_val[7:0])
            8'h00: begin ctl_len = str_rom[str_off0]; for (i = 0; i < ctl_len; i = i + 1) ctl_buf[i] = str_rom[str_off0+i]; end
            8'h01: begin ctl_len = str_rom[str_off1]; for (i = 0; i < ctl_len; i = i + 1) ctl_buf[i] = str_rom[str_off1+i]; end
            8'h02: begin ctl_len = str_rom[str_off2]; for (i = 0; i < ctl_len; i = i + 1) ctl_buf[i] = str_rom[str_off2+i]; end
            default: c_stall = 1'b1;
          endcase
        end
        default: c_stall = 1'b1;          // device-qualifier etc.: full-speed-only -> request error
      endcase
    end
  endtask

  task std_request;
    begin
      case (s_req)
        `USB_REQ_GET_STATUS: begin ctl_buf[0] = 8'h00; ctl_buf[1] = 8'h00; ctl_len = 2; end
        `USB_REQ_CLEAR_FEATURE, `USB_REQ_SET_FEATURE: ;                  // accepted, no effect
        `USB_REQ_SET_ADDRESS: begin pend_addr = s_val[6:0]; addr_pending = 1'b1; end
        `USB_REQ_GET_DESCRIPTOR: get_descriptor;
        `USB_REQ_GET_CONFIG: begin ctl_buf[0] = cfg_val; ctl_len = 1; end
        `USB_REQ_SET_CONFIG: begin
          if (s_val[7:0] <= 8'h01) begin cfg_val = s_val[7:0]; alt1 = 1'b0; alt2 = 1'b0; end
          else c_stall = 1'b1;
        end
        `USB_REQ_GET_INTERFACE: begin
          case (s_idx)
            16'd0: ctl_buf[0] = 8'h00;
            16'd1: ctl_buf[0] = {7'b0, alt1};
            16'd2: ctl_buf[0] = {7'b0, alt2};
            default: c_stall = 1'b1;
          endcase
          ctl_len = 1;
        end
        `USB_REQ_SET_INTERFACE: begin
          if (cfg_val != 8'h01 || s_val > 16'd1) c_stall = 1'b1;
          else case (s_idx)
            16'd0: if (s_val != 0) c_stall = 1'b1;
            16'd1: alt1 = s_val[0];
            16'd2: alt2 = s_val[0];
            default: c_stall = 1'b1;
          endcase
        end
        default: c_stall = 1'b1;
      endcase
    end
  endtask

  task class_request;
    begin
      case (s_bm)
        8'h22: begin   // SET_CUR sampling frequency (endpoint)
          if (s_req == `UAC_REQ_SET_CUR && s_val == 16'h0100 && s_len == 16'd3 &&
              (s_idx == 16'h0081 || s_idx == 16'h0001))
            pend_set = (s_idx == 16'h0081) ? 1 : 2;
          else c_stall = 1'b1;
        end
        8'hA2: begin   // GET_CUR sampling frequency
          if (s_req == `UAC_REQ_GET_CUR && s_val == 16'h0100 && (s_idx == 16'h0081 || s_idx == 16'h0001)) begin
            ctl_buf[0] = (s_idx == 16'h0081) ? freq_in[7:0]   : freq_out[7:0];
            ctl_buf[1] = (s_idx == 16'h0081) ? freq_in[15:8]  : freq_out[15:8];
            ctl_buf[2] = (s_idx == 16'h0081) ? freq_in[23:16] : freq_out[23:16];
            ctl_len = 3;
          end else c_stall = 1'b1;
        end
        8'h21: begin   // SET_CUR mute (feature unit 2, interface 0)
          if (s_req == `UAC_REQ_SET_CUR && s_val == 16'h0100 && s_idx == 16'h0200 && s_len == 16'd1)
            pend_set = 3;
          else c_stall = 1'b1;
        end
        8'hA1: begin   // GET_CUR mute
          if (s_req == `UAC_REQ_GET_CUR && s_val == 16'h0100 && s_idx == 16'h0200) begin
            ctl_buf[0] = {7'b0, mute}; ctl_len = 1;
          end else c_stall = 1'b1;
        end
        default: c_stall = 1'b1;
      endcase
    end
  endtask

  // Execute the SETUP just received
  task do_setup;
    begin
      c_stall = 1'b0; cstage = 0; c_dtog = 1'b1; ctl_len = 0; ctl_pos = 0;
      c_ack_pend = 1'b0; st_ack_pend = 1'b0; pend_set = 0; addr_pending = 1'b0;
      case (s_bm[6:5])
        2'b00:   std_request;
        2'b01:   class_request;
        default: c_stall = 1'b1;
      endcase
      if (VERBOSE)
        $display("[%0t] UAC-DEV: SETUP bm=%02h req=%02h val=%04h idx=%04h len=%0d %s", $time,
                 s_bm, s_req, s_val, s_idx, s_len, c_stall ? "-> STALL" : "");
      if (ctl_len > s_len) ctl_len = s_len;
      if (s_len == 16'd0)          cstage = 3;         // no data: status IN
      else if (s_bm[7])            cstage = 1;         // device -> host data stage
      else                         cstage = 2;         // host -> device data stage
    end
  endtask

  // Apply a SET_CUR once its data stage has arrived. Returns via c_stall.
  task apply_set;
    reg [23:0] f;
    begin
      case (pend_set)
        1, 2: begin
          f = {ctl_buf[2], ctl_buf[1], ctl_buf[0]};
          if (f == 24'd48000) begin
            if (pend_set == 1) freq_in = f; else freq_out = f;
            if (VERBOSE) $display("[%0t] UAC-DEV: sampling frequency set to %0d Hz", $time, f);
          end else c_stall = 1'b1;                     // unsupported rate
        end
        3: begin mute = ctl_buf[0][0]; if (VERBOSE) $display("[%0t] UAC-DEV: mute = %0b", $time, mute); end
        default: ;
      endcase
      pend_set = 0;
    end
  endtask

  //======================================================== packet dispatcher
  task handle_in;
    integer i;
    begin
      if (last_ep == 4'd0) begin
        if (c_stall && (cstage == 1 || cstage == 3)) tx_hs(`USB_PID_STALL);
        else if (cstage == 1) begin
          c_chunk = ctl_len - ctl_pos;
          if (c_chunk > 64) c_chunk = 64;
          for (i = 0; i < c_chunk; i = i + 1) txb[i] = ctl_buf[ctl_pos + i];
          tx_data(c_dtog ? `USB_PID_DATA1 : `USB_PID_DATA0, c_chunk);
          c_ack_pend = 1'b1;
        end else if (cstage == 3) begin
          tx_data(`USB_PID_DATA1, 0);                  // status stage: zero-length DATA1
          st_ack_pend = 1'b1;
        end else tx_hs(`USB_PID_NAK);
      end else if (last_ep == 4'd1 && cfg_val == 8'h01 && alt1) begin
        for (i = 0; i < 192; i = i + 1) txb[i] = (i + iso_seq) & 8'hFF;   // test pattern
        tx_data(`USB_PID_DATA0, 192);                  // isochronous: no handshake
        iso_in_cnt = iso_in_cnt + 1;  iso_seq = iso_seq + 1;
      end                                              // else: endpoint not active, stay silent
    end
  endtask

  task handle_data(input [3:0] pid);
    integer i, n;
    begin
      n = rx_n - 3;
      if (!data_crc_ok(0)) begin
        if (VERBOSE) $display("[%0t] UAC-DEV: DATA packet CRC error - dropped", $time);
      end else if (last_tok == `USB_PID_SETUP && last_ep == 4'd0) begin
        if (n == 8 && pid == `USB_PID_DATA0) begin
          s_bm = rxb[1]; s_req = rxb[2]; s_val = {rxb[4], rxb[3]};
          s_idx = {rxb[6], rxb[5]}; s_len = {rxb[8], rxb[7]};
          tx_hs(`USB_PID_ACK);
          do_setup;
        end
      end else if (last_tok == `USB_PID_OUT && last_ep == 4'd0) begin
        if (cstage == 2) begin
          for (i = 0; i < n; i = i + 1) ctl_buf[ctl_pos + i] = rxb[1 + i];
          ctl_pos = ctl_pos + n;
          if (n < 64 || ctl_pos >= s_len) begin apply_set; cstage = 3; end
          if (c_stall) tx_hs(`USB_PID_STALL); else tx_hs(`USB_PID_ACK);
        end else if (cstage == 4 && n == 0) begin
          tx_hs(`USB_PID_ACK);  cstage = 0;            // status stage done
        end else tx_hs(`USB_PID_STALL);
      end else if (last_tok == `USB_PID_OUT && last_ep == 4'd1) begin
        if (cfg_val == 8'h01 && alt2) begin           // isochronous OUT: no handshake
          iso_out_cnt = iso_out_cnt + 1;  iso_out_bytes = iso_out_bytes + n;
        end
      end
      last_tok = 4'h0;
    end
  endtask

  task handle_ack;
    begin
      if (c_ack_pend) begin
        c_ack_pend = 1'b0;
        ctl_pos = ctl_pos + c_chunk;  c_dtog = ~c_dtog;
        if (c_chunk < 64 || ctl_pos >= s_len) cstage = 4;   // data stage complete
      end else if (st_ack_pend) begin
        st_ack_pend = 1'b0;  cstage = 0;
        if (addr_pending) begin
          dev_addr = pend_addr;  addr_pending = 1'b0;
          if (VERBOSE) $display("[%0t] UAC-DEV: address set to %0d", $time, dev_addr);
        end
      end
      last_tok = 4'h0;
    end
  endtask

  task dispatch;
    reg [10:0] tk;
    begin
      case (rxb[0][3:0])
        `USB_PID_SOF: begin
          if (rx_n == 3) frame_no = {rxb[2][2:0], rxb[1]};
          last_tok = 4'h0;
        end
        `USB_PID_SETUP, `USB_PID_OUT, `USB_PID_IN: begin
          last_tok = 4'h0;
          if (rx_n == 3) begin
            tk = {rxb[2][2:0], rxb[1]};
            if (usb_crc5(tk) == rxb[2][7:3] && tk[6:0] == dev_addr) begin
              last_tok = rxb[0][3:0];  last_ep = tk[10:7];
              if (last_tok == `USB_PID_IN) begin handle_in; last_tok = 4'h0; end
            end
          end
        end
        `USB_PID_DATA0, `USB_PID_DATA1: handle_data(rxb[0][3:0]);
        `USB_PID_ACK:                   handle_ack;
        default:                        last_tok = 4'h0;
      endcase
    end
  endtask

  //=============================================================== main loop
  initial begin : main
    #1;
    forever begin
      rx_packet;
      if (rx_ok) dispatch;
    end
  end

endmodule

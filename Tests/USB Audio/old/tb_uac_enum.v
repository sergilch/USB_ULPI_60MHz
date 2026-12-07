//=============================================================================
// tb_uac_enum.v
//
// Enumeration testbench for an entry-level USB Audio Class 1.0 interface
// (Behringer U-PHORIA UM2 style).
//
//   ulpi_link_bfm  (template; plays the USB host LINK, issues ULPI traffic)
//        | ULPI 60 MHz
//   usb3320_phy    (behavioural USB3320, host mode)
//        | D+/D-   (digital nets, or electrical nets + usb_cable with USB_AMS)
//   uac_device     (device under test: UM2-style audio interface)
//
// The testbench contains a minimal USB *host stack* (token/data/handshake
// generation with CRC5/CRC16, control-transfer helpers) built on top of the
// template's link_tx_packet / rx monitor, then runs the standard enumeration:
//   PHY ID check -> host config -> VBUS on -> attach detect -> bus reset ->
//   GET_DESCRIPTOR(8) -> SET_ADDRESS -> GET_DESCRIPTOR(device/config/strings)
//   -> device-qualifier STALL -> SET_CONFIGURATION -> SET_INTERFACE ->
//   UAC1 class requests -> isochronous IN/OUT.
//
// Parameters: FAST=1 shortens debounce/reset/recovery times for simulation
// (USB spec: 100 ms debounce, >=10 ms reset, 10 ms recovery).
//=============================================================================
`timescale 1ns/1ps
`ifdef USB_AMS
`include "disciplines.vams"
`endif
`include "ulpi_defs.vh"
`include "usb_defs.vh"

module tb_uac_enum;

  parameter integer FAST        = 1;
  parameter [15:0]  DUT_VID     = 16'h1397;       // must match uac_device VID/PID
  parameter [15:0]  DUT_PID     = 16'h0000;
  parameter integer RESET_BYTES = FAST ? 96    : 15000;   // 0x00 bytes @ 0.667 us
  parameter integer DEBOUNCE_US = FAST ? 5     : 100000;
  parameter integer RECOVER_US  = FAST ? 5     : 10000;
  parameter integer TXMAX       = (RESET_BYTES > 400) ? 16384 : 512;
  localparam integer RX_TMO     = 4000;           // clocks (66 us)

  //------------------------------------------------------------------- nets
  wire        clk, dir, nxt, stp, vbus;
  wire [7:0]  data;
`ifdef USB_AMS
  electrical dp_h, dm_h, dp_d, dm_d, vbus;
`else
  wire dp_h, dm_h;
`endif

  ulpi_link_bfm #(.TCQ(1.0), .NXT_TIMEOUT(4000), .TX_MAX(TXMAX), .RX_MAX(512)) u_link (
    .clk(clk), .dir(dir), .nxt(nxt), .data(data), .stp(stp));

  usb3320_phy u_phy (
    .clk(clk), .data(data), .dir(dir), .nxt(nxt), .stp(stp),
    .dp(dp_h), .dm(dm_h), .vbus(vbus));

`ifdef USB_AMS
  usb_cable u_cab (.a_dp(dp_h), .a_dm(dm_h), .b_dp(dp_d), .b_dm(dm_d));
  uac_device #(.VID(DUT_VID), .PID(DUT_PID)) u_dev (.dp(dp_d), .dm(dm_d), .vbus(vbus));
`else
  uac_device #(.VID(DUT_VID), .PID(DUT_PID)) u_dev (.dp(dp_h), .dm(dm_h), .vbus(vbus));
`endif

  //------------------------------------------------------ host-stack state
`include "usb_crc.vh"

  integer     errors, i, res, rx_snap, rd_len;
  reg  [7:0]  rd_buf  [0:511];
  reg  [7:0]  out_buf [0:63];
  reg  [6:0]  cur_addr;
  reg         ok, got;
  reg  [15:0] frame;

  task check(input cond, input [8*64-1:0] msg);
    begin
      if (cond) $display("[%0t] TB PASS: %0s", $time, msg);
      else begin errors = errors + 1; $display("[%0t] TB FAIL: %0s", $time, msg); end
    end
  endtask

  //-------------------------------------------------- packet-level helpers
  task send_token(input [3:0] pid, input [6:0] a, input [3:0] ep);
    reg [10:0] d;
    begin
      d = {ep, a};
      u_link.tx_buf[0] = d[7:0];
      u_link.tx_buf[1] = {usb_crc5(d), d[10:8]};
      u_link.link_tx_packet(pid, 2);
    end
  endtask

  task send_sof;
    reg [10:0] d;
    begin
      d = frame[10:0];  frame = frame + 1;
      u_link.tx_buf[0] = d[7:0];
      u_link.tx_buf[1] = {usb_crc5(d), d[10:8]};
      u_link.link_tx_packet(`USB_PID_SOF, 2);
    end
  endtask

  // payload must already be in u_link.tx_buf[0..n-1]; CRC16 is appended here
  task send_data(input [3:0] pid, input integer n);
    reg [15:0] c; integer j;
    begin
      c = 16'hFFFF;
      for (j = 0; j < n; j = j + 1) c = usb_crc16_byte(c, u_link.tx_buf[j]);
      c = ~c;
      u_link.tx_buf[n]   = c[7:0];
      u_link.tx_buf[n+1] = c[15:8];
      u_link.link_tx_packet(pid, n + 2);
    end
  endtask

  task send_hs(input [3:0] pid);
    begin u_link.link_tx_packet(pid, 0); end
  endtask

  task mark;  begin rx_snap = u_link.rx_pkt_cnt; end endtask

  task wait_rx(input integer tmo, output g);
    integer t;
    begin
      t = 0;
      while (u_link.rx_pkt_cnt == rx_snap && t < tmo) begin @(posedge clk); t = t + 1; end
      g = (u_link.rx_pkt_cnt != rx_snap);
    end
  endtask

  function is_hs(input [3:0] pid);
    is_hs = (u_link.rx_len == 1) && (u_link.rx_buf[0] == {~pid, pid});
  endfunction

  task expect_hs(input [3:0] pid, output o);
    reg g;
    begin
      wait_rx(RX_TMO, g);
      o = g && is_hs(pid);
      if (!o) $display("[%0t] TB: expected handshake %h, got=%0d len=%0d b0=%02h",
                       $time, pid, g, u_link.rx_len, u_link.rx_buf[0]);
    end
  endtask

  // Validate a received DATAx packet (PID, CRC16); payload -> rd_buf[off...]
  task take_data(input [3:0] pid, input integer off, output o, output integer n);
    reg [15:0] c; integer j;
    begin
      o = 1'b1;  n = u_link.rx_len - 3;
      if (u_link.rx_buf[0] != {~pid, pid} || u_link.rx_len < 3) o = 1'b0;
      else begin
        c = 16'hFFFF;
        for (j = 1; j < u_link.rx_len - 2; j = j + 1) c = usb_crc16_byte(c, u_link.rx_buf[j]);
        c = ~c;
        if (u_link.rx_buf[u_link.rx_len-2] != c[7:0] || u_link.rx_buf[u_link.rx_len-1] != c[15:8]) o = 1'b0;
        for (j = 0; j < n; j = j + 1) rd_buf[off + j] = u_link.rx_buf[1 + j];
      end
    end
  endtask

  //----------------------------------------- control-transfer building blocks
  // res: 0 = OK, 1 = device STALLed, 2 = timeout / protocol error
  task ctl_setup(input [7:0] bm, input [7:0] br, input [15:0] wv, input [15:0] wi,
                 input [15:0] wl, output o);
    begin
      mark;
      send_token(`USB_PID_SETUP, cur_addr, 4'd0);
      u_link.tx_buf[0] = bm;       u_link.tx_buf[1] = br;
      u_link.tx_buf[2] = wv[7:0];  u_link.tx_buf[3] = wv[15:8];
      u_link.tx_buf[4] = wi[7:0];  u_link.tx_buf[5] = wi[15:8];
      u_link.tx_buf[6] = wl[7:0];  u_link.tx_buf[7] = wl[15:8];
      send_data(`USB_PID_DATA0, 8);
      expect_hs(`USB_PID_ACK, o);
    end
  endtask

  task ctl_in_data(input integer wlen, output integer r);
    reg g, o, done; reg [3:0] dpid; integer n;
    begin
      r = 0; rd_len = 0; dpid = `USB_PID_DATA1; done = 1'b0;
      while (!done && r == 0) begin
        mark;
        send_token(`USB_PID_IN, cur_addr, 4'd0);
        wait_rx(RX_TMO, g);
        if (!g)                          begin r = 2; $display("[%0t] TB: IN timeout", $time); end
        else if (is_hs(`USB_PID_STALL))  r = 1;
        else if (is_hs(`USB_PID_NAK))    r = 2;
        else begin
          take_data(dpid, rd_len, o, n);
          if (!o) begin r = 2; $display("[%0t] TB: bad DATA packet (pid/CRC)", $time); end
          else begin
            rd_len = rd_len + n;
            send_hs(`USB_PID_ACK);
            dpid = (dpid == `USB_PID_DATA1) ? `USB_PID_DATA0 : `USB_PID_DATA1;
            if (n < 64 || rd_len >= wlen) done = 1'b1;
          end
        end
      end
    end
  endtask

  task ctl_status_out(output integer r);
    reg o;
    begin
      mark;
      send_token(`USB_PID_OUT, cur_addr, 4'd0);
      send_data(`USB_PID_DATA1, 0);
      expect_hs(`USB_PID_ACK, o);
      r = o ? 0 : 2;
    end
  endtask

  task ctl_status_in(output integer r);
    reg g, o; integer n;
    begin
      mark;
      send_token(`USB_PID_IN, cur_addr, 4'd0);
      wait_rx(RX_TMO, g);
      if (!g) r = 2;
      else if (is_hs(`USB_PID_STALL)) r = 1;
      else begin
        take_data(`USB_PID_DATA1, 0, o, n);
        if (o && n == 0) begin send_hs(`USB_PID_ACK); r = 0; end
        else r = 2;
      end
    end
  endtask

  task ctl_read(input [7:0] bm, input [7:0] br, input [15:0] wv, input [15:0] wi,
                input [15:0] wl, output integer r);
    reg o; integer r2;
    begin
      ctl_setup(bm, br, wv, wi, wl, o);
      if (!o) r = 2;
      else begin
        ctl_in_data(wl, r);
        if (r == 0) begin ctl_status_out(r2); r = r2; end
      end
    end
  endtask

  task ctl_write(input [7:0] bm, input [7:0] br, input [15:0] wv, input [15:0] wi,
                 input integer n, output integer r);
    reg o, g; integer j;
    begin
      ctl_setup(bm, br, wv, wi, n, o);
      if (!o) r = 2;
      else begin
        r = 0;
        if (n > 0) begin
          mark;
          send_token(`USB_PID_OUT, cur_addr, 4'd0);
          for (j = 0; j < n; j = j + 1) u_link.tx_buf[j] = out_buf[j];
          send_data(`USB_PID_DATA1, n);
          wait_rx(RX_TMO, g);
          if (!g) r = 2; else if (is_hs(`USB_PID_STALL)) r = 1; else if (!is_hs(`USB_PID_ACK)) r = 2;
        end
        if (r == 0) ctl_status_in(r);
      end
    end
  endtask

  //----------------------------------------------------- bring-up helpers
  task wait_attach(input integer tmo_us, output o);
    integer t;
    begin
      o = 1'b0; t = 0;
      while (!o && t < tmo_us * 60) begin
        if (u_link.rxcmd_linestate(u_link.last_rxcmd) == 2'b01 &&
            u_link.rxcmd_vbusstate(u_link.last_rxcmd) == 2'b11) o = 1'b1;
        else begin @(posedge clk); t = t + 1; end
      end
    end
  endtask

  task bus_reset;
    begin
      u_link.link_reg_write(`ULPI_REG_FUNC_CTRL, 8'h55);        // OpMode=10 (raw)
      u_link.link_tx_packet(4'h0, RESET_BYTES);                 // NOPID + 0x00 bytes => SE0
      u_link.link_reg_write(`ULPI_REG_FUNC_CTRL, 8'h45);        // back to normal
      #(RECOVER_US * 1000);
    end
  endtask

  task print_string(input integer idx);
    reg [8*32-1:0] sbuf; integer j, r;
    begin
      sbuf = 0;
      ctl_read(8'h80, `USB_REQ_GET_DESCRIPTOR, {`USB_DT_STRING, idx[7:0]}, 16'h0409, 16'd64, r);
      if (r == 0 && idx != 0) begin
        for (j = 0; j < (rd_buf[0] - 2) / 2; j = j + 1) sbuf = {sbuf[8*31-1:0], rd_buf[2 + 2*j]};
        $display("[%0t] TB: string[%0d] = \"%0s\"", $time, idx, sbuf);
      end
      check(r == 0, "GET_DESCRIPTOR(string) completes");
    end
  endtask

  //--------------------------------------- configuration descriptor walker
  task parse_cfg(input integer n);
    integer p, len, typ, nif, nep, nac;
    begin
      p = 0; nif = 0; nep = 0; nac = 0;
      while (p < n && rd_buf[p] != 0) begin
        len = rd_buf[p]; typ = rd_buf[p+1];
        case (typ)
          8'h04: begin nif = nif + 1;
                   $display("   IF  num=%0d alt=%0d neps=%0d class=%0d sub=%0d", rd_buf[p+2], rd_buf[p+3],
                            rd_buf[p+4], rd_buf[p+5], rd_buf[p+6]); end
          8'h05: begin nep = nep + 1;
                   $display("   EP  addr=0x%02h attr=0x%02h maxpkt=%0d", rd_buf[p+2], rd_buf[p+3],
                            {rd_buf[p+5], rd_buf[p+4]}); end
          8'h24: nac = nac + 1;
          default: ;
        endcase
        p = p + len;
      end
      check(p == n,             "config descriptor chain ends exactly at wTotalLength");
      check(rd_buf[4] == 8'd3,  "bNumInterfaces == 3 (AC + capture + playback)");
      check(nif == 5,           "5 interface descriptors (IF0, IF1 alt0/1, IF2 alt0/1)");
      check(nep == 2,           "2 isochronous endpoints");
      check(nac >= 10,          "class-specific descriptors present");
    end
  endtask

  //=============================================================== main test
  reg [15:0] tot_len;
  integer    r2;

  initial begin
    errors = 0; cur_addr = 7'd0; frame = 16'd0;
    for (i = 0; i < TXMAX; i = i + 1) u_link.tx_buf[i] = 8'h00;
    #1000;
    u_link.link_idle(10);

    //---- 1. PHY identification and register access ------------------------
    $display("\n=== Step 1: USB3320 register access ===");
    u_link.link_check_reg(`ULPI_REG_VENDOR_ID_LOW,   8'h24, 8'hFF);
    u_link.link_check_reg(`ULPI_REG_VENDOR_ID_HIGH,  8'h04, 8'hFF);
    u_link.link_check_reg(`ULPI_REG_PRODUCT_ID_LOW,  8'h07, 8'hFF);
    u_link.link_check_reg(`ULPI_REG_PRODUCT_ID_HIGH, 8'h00, 8'hFF);
    u_link.link_reg_write(`ULPI_REG_SCRATCH, 8'hA5);
    u_link.link_check_reg(`ULPI_REG_SCRATCH, 8'hA5, 8'hFF);
    u_link.link_reg_write(`ULPI_REG_SCRATCH_SET, 8'h0F);
    u_link.link_reg_write(`ULPI_REG_SCRATCH_CLR, 8'hA0);
    u_link.link_check_reg(`ULPI_REG_SCRATCH, 8'h0F, 8'hFF);

    //---- 2. host-mode configuration, VBUS, attach --------------------------
    $display("\n=== Step 2: host configuration / VBUS / attach ===");
    u_link.link_reg_write(`ULPI_REG_FUNC_CTRL, 8'h45);   // FS xcvr, FS term, normal, SuspendM=1
    u_link.link_reg_write(`ULPI_REG_OTG_CTRL,  8'h26);   // D+/D- pull-downs, DrvVbus
    wait_attach(500, ok);
    check(ok, "device attach detected (LineState=J, VbusValid)");
    #(DEBOUNCE_US * 1000);

    //---- 3. bus reset, recovery ------------------------------------------
    $display("\n=== Step 3: bus reset ===");
    bus_reset;
    check(u_dev.u_core.bus_resets >= 1, "device saw bus reset (SE0 > 2.5 us)");
    send_sof;

    //---- 4. first GET_DESCRIPTOR(device, 8) at address 0 -------------------
    $display("\n=== Step 4: GET_DESCRIPTOR(device, 8 bytes) @ addr 0 ===");
    ctl_read(8'h80, `USB_REQ_GET_DESCRIPTOR, {`USB_DT_DEVICE, 8'h00}, 16'h0000, 16'd8, res);
    check(res == 0 && rd_len == 8, "8-byte device descriptor received");
    check(rd_buf[0] == 8'd18 && rd_buf[1] == 8'h01, "bLength=18, bDescriptorType=DEVICE");
    check(rd_buf[7] == 8'd64, "bMaxPacketSize0 = 64");

    //---- 5. SET_ADDRESS ---------------------------------------------------
    $display("\n=== Step 5: SET_ADDRESS(5) ===");
    ctl_write(8'h00, `USB_REQ_SET_ADDRESS, 16'd5, 16'h0000, 0, res);
    check(res == 0, "SET_ADDRESS status stage completed");
    #(RECOVER_US * 1000 / 5);
    cur_addr = 7'd5;
    check(u_dev.u_core.dev_addr == 7'd5, "device now answers at address 5");
    mark; send_token(`USB_PID_IN, 7'd0, 4'd0); wait_rx(RX_TMO, got);
    check(!got, "device ignores address 0 after SET_ADDRESS");

    //---- 6. full device descriptor ---------------------------------------
    $display("\n=== Step 6: GET_DESCRIPTOR(device, 18) ===");
    ctl_read(8'h80, `USB_REQ_GET_DESCRIPTOR, {`USB_DT_DEVICE, 8'h00}, 16'h0000, 16'd18, res);
    check(res == 0 && rd_len == 18, "18-byte device descriptor received");
    check({rd_buf[9], rd_buf[8]}   == DUT_VID, "idVendor matches");
    check({rd_buf[11], rd_buf[10]} == DUT_PID, "idProduct matches");
    check({rd_buf[3], rd_buf[2]}   == 16'h0200, "bcdUSB = 2.00");
    check(rd_buf[17] == 8'd1, "bNumConfigurations = 1");

    //---- 7. configuration descriptor (9 bytes, then full) ----------------
    $display("\n=== Step 7: GET_DESCRIPTOR(configuration) ===");
    ctl_read(8'h80, `USB_REQ_GET_DESCRIPTOR, {`USB_DT_CONFIG, 8'h00}, 16'h0000, 16'd9, res);
    check(res == 0 && rd_len == 9, "9-byte configuration header received");
    tot_len = {rd_buf[3], rd_buf[2]};
    $display("   wTotalLength = %0d", tot_len);
    ctl_read(8'h80, `USB_REQ_GET_DESCRIPTOR, {`USB_DT_CONFIG, 8'h00}, 16'h0000, tot_len, res);
    check(res == 0 && rd_len == tot_len, "full configuration descriptor received");
    parse_cfg(rd_len);

    //---- 8. strings, device qualifier ------------------------------------
    $display("\n=== Step 8: strings / device qualifier ===");
    print_string(0);
    print_string(1);
    print_string(2);
    ctl_read(8'h80, `USB_REQ_GET_DESCRIPTOR, {`USB_DT_DEVQUAL, 8'h00}, 16'h0000, 16'd10, res);
    check(res == 1, "device-qualifier request STALLed (full-speed-only device)");

    //---- 9. configure ------------------------------------------------------
    $display("\n=== Step 9: SET_CONFIGURATION / SET_INTERFACE ===");
    ctl_write(8'h00, `USB_REQ_SET_CONFIG, 16'd1, 16'h0000, 0, res);
    check(res == 0, "SET_CONFIGURATION(1)");
    ctl_read(8'h80, `USB_REQ_GET_CONFIG, 16'h0000, 16'h0000, 16'd1, res);
    check(res == 0 && rd_buf[0] == 8'd1, "GET_CONFIGURATION == 1");
    ctl_write(8'h01, `USB_REQ_SET_INTERFACE, 16'd1, 16'd1, 0, res);
    check(res == 0, "SET_INTERFACE(IF1, alt1) capture on");
    ctl_write(8'h01, `USB_REQ_SET_INTERFACE, 16'd1, 16'd2, 0, res);
    check(res == 0, "SET_INTERFACE(IF2, alt1) playback on");
    ctl_read(8'h81, `USB_REQ_GET_INTERFACE, 16'h0000, 16'd1, 16'd1, res);
    check(res == 0 && rd_buf[0] == 8'd1, "GET_INTERFACE(IF1) == 1");
    ctl_write(8'h01, `USB_REQ_SET_INTERFACE, 16'd1, 16'd7, 0, res);
    check(res == 1, "SET_INTERFACE to a non-existent interface STALLs");
    ctl_write(8'h01, `USB_REQ_SET_INTERFACE, 16'd1, 16'd1, 0, res);   // restore (idempotent)

    //---- 10. UAC1 class requests -------------------------------------------
    $display("\n=== Step 10: Audio Class requests ===");
    out_buf[0] = 8'h80; out_buf[1] = 8'hBB; out_buf[2] = 8'h00;            // 48000 Hz
    ctl_write(8'h22, `UAC_REQ_SET_CUR, 16'h0100, 16'h0081, 3, res);
    check(res == 0, "SET_CUR sampling frequency 48 kHz (EP 0x81)");
    ctl_read(8'hA2, `UAC_REQ_GET_CUR, 16'h0100, 16'h0081, 16'd3, res);
    check(res == 0 && rd_len == 3 && {rd_buf[2], rd_buf[1], rd_buf[0]} == 24'd48000,
          "GET_CUR sampling frequency == 48000");
    out_buf[0] = 8'h44; out_buf[1] = 8'hAC; out_buf[2] = 8'h00;            // 44100 Hz
    ctl_write(8'h22, `UAC_REQ_SET_CUR, 16'h0100, 16'h0081, 3, res);
    check(res == 1, "unsupported rate 44.1 kHz rejected with STALL");
    out_buf[0] = 8'h01;
    ctl_write(8'h21, `UAC_REQ_SET_CUR, 16'h0100, 16'h0200, 1, res);
    check(res == 0, "SET_CUR MUTE = 1 (feature unit 2)");
    ctl_read(8'hA1, `UAC_REQ_GET_CUR, 16'h0100, 16'h0200, 16'd1, res);
    check(res == 0 && rd_buf[0] == 8'h01, "GET_CUR MUTE == 1");

    //---- 11. isochronous streaming -------------------------------------------
    $display("\n=== Step 11: isochronous IN / OUT ===");
    send_sof;
    mark; send_token(`USB_PID_IN, cur_addr, 4'd1); wait_rx(RX_TMO * 2, got);
    take_data(`USB_PID_DATA0, 0, ok, r2);
    check(got && ok && r2 == 192, "iso IN: DATA0, 192 bytes, CRC16 valid");
    check(rd_buf[1] == ((rd_buf[0] + 1) & 8'hFF) && rd_buf[191] == ((rd_buf[0] + 191) & 8'hFF),
          "iso IN payload follows the counter pattern");
    send_sof;
    send_token(`USB_PID_OUT, cur_addr, 4'd1);
    for (i = 0; i < 192; i = i + 1) u_link.tx_buf[i] = i[7:0] ^ 8'h5A;
    send_data(`USB_PID_DATA0, 192);
    #20000;
    check(u_dev.u_core.iso_out_cnt == 1 && u_dev.u_core.iso_out_bytes == 192,
          "iso OUT: device received one 192-byte packet");

    //---- done ---------------------------------------------------------------
    u_link.link_idle(20);
    $display("\n==========================================================");
    errors = errors + u_link.err_cnt + u_phy.u_core.underrun;
    if (errors == 0) $display("[%0t] *** ENUMERATION TESTBENCH PASSED ***", $time);
    else             $display("[%0t] *** ENUMERATION TESTBENCH FAILED (%0d errors) ***", $time, errors);
    $display("==========================================================");
    $finish;
  end

  initial begin
    #(FAST ? 40_000_000 : 400_000_000);
    $display("TB: GLOBAL TIMEOUT");
    $finish;
  end

`ifdef DUMP_VCD
  initial begin $dumpfile("tb_uac_enum.vcd"); $dumpvars(0, tb_uac_enum); end
`endif
endmodule

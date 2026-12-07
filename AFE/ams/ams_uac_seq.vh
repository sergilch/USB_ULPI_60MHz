//-----------------------------------------------------------------------------
// ams_uac_seq.vh - host enumeration and streaming of a full-speed USB audio
//                  interface (USB Audio Class 1.0, 2 in / 2 out, 16 bit,
//                  48 kHz) through the PHY's ULPI interface: Link model,
//                  sequence and checks
//
// Included inside the top module of
//   * AFE/ams/tb_ams_uac.vams   (Spectre AMS, Verilog-A AFE + Verilog-A device)
//   * tb_ams_uac_shadow.v       (Icarus, afe_*_bm.v + fs_uac_bm.v)
// Steps after the draft Tests/USB Audio/old/tb_uac_enum.v; host tasks,
// attach and bus reset as ams_msc_seq.vh; the Link is ulpi_link_bfm of
// Tests/USB ULPI Mouse/ulpi_tb_template.v, which the top includes at file
// level.
//
// The top provides:
//   wire       ulpi_clk, ulpi_dir, ulpi_nxt, ulpi_stp;  wire [7:0] ulpi_data;
//   reg        por_n, resetb;          (both start at 0)
//   `AMS_VDP / `AMS_VDM               line voltages in volts (real)
//
// Sequence (the testbench plays the USB host / Link, the PHY is ams_ulpi_phy;
// the device is usb_fs_uac.va / fs_uac_bm.v of Tests/USB Audio/):
//   1. Power-on, RESETB; Vendor / Product ID (0424h / 0007h), scratch register.
//   2. Host mode (OTG Control 66h, Function Control 45h = FS host); the
//      device's D+ pull-up makes LineState J (full speed); line levels.
//   3. Bus reset by the 45 Ohm terminations (Function Control 50h), line SE0.
//   4. Enumeration: GET_DESCRIPTOR(device, 8) at address 0, SET_ADDRESS(5),
//      device descriptor (18 B: bcdUSB 2.00, class in interface, VID / PID),
//      GET_DESCRIPTOR(device qualifier) STALLs (full-speed-only device),
//      configuration descriptor 9 B then 184 B (three data packets): 3
//      interfaces, 5 interface descriptors (AudioControl; capture and
//      playback AudioStreaming, alt 0 / 1), 2 isochronous endpoints (81h
//      async, 01h adaptive, 192 B), FORMAT_TYPE_I 2 ch 16 bit 48 kHz;
//      strings 0 (LANGID 0409h), 1 "ACME", 2 "VA FS Audio 2x2".
//   5. GET_STATUS, SET_CONFIGURATION(1) / GET_CONFIGURATION,
//      SET_INTERFACE(1, 1), SET_INTERFACE(2, 1) / GET_INTERFACE.
//   6. Audio Class requests: SET_CUR / GET_CUR sampling frequency 48 kHz on
//      EP 81h; SET_CUR 44.1 kHz on EP 01h is rejected (status stage STALL) and
//      GET_CUR still reads 48 kHz; SET_CUR / GET_CUR feature unit 2 mute 1 / 0.
//   7. Isochronous streaming (one SOF per frame): three capture packets on
//      EP1 IN (192 B, DATA0, pattern (n + seq) & FFh, seq 0..2; no handshake);
//      a 192 B playback packet (stereo 16-bit PCM ramp) on EP1 OUT, read back
//      through the device's loopback on the next EP1 IN (OUT data -> PHY TX ->
//      line -> device -> line -> PHY RX -> Link unchanged); an OUT packet with
//      a corrupted CRC16 is dropped by the device (the next IN carries the
//      pattern again); SET_INTERFACE(1, 0) stops the capture endpoint (IN gets
//      no response).
//   Every packet goes Link -> ULPI TXCMD -> PHY TX path -> AFE -> line ->
//   device, and back line -> AFE -> PHY RX path -> RXCMD / ULPI data -> Link.
//
// Times are scaled against USB 2.0 as in ams_msc_seq.vh (debounce, reset,
// recovery 10 us each); SOFs are sent once per transfer / iso frame, not every
// 1 ms (the model has no suspend and no frame timing).  Simulated time about
// 3 ms.
//
// Result line: TEST PASSED / TEST FAILED: <n> error(s) / TEST FAILED: timeout.
//-----------------------------------------------------------------------------

    // ------------------------------------------------------------ parameters
    localparam [6:0] DEV_ADDR     = 7'd5;
    localparam integer RX_TO       = 60000;     // RX wait timeout [60 MHz clocks] (1 ms)
    localparam integer RX_TO_NONE  = 3000;      // "no response" window [60 MHz clocks] (50 us)
    localparam integer T_DEBOUNCE  = 10_000;    // ns, scaled (spec: 100 ms)
    localparam integer T_RESET     = 10_000;    // ns, scaled (spec: >= 10 ms SE0)
    localparam integer T_RECOVERY  = 10_000;    // ns, scaled (spec: 10 ms reset recovery)
    localparam integer T_SETADDR   = 10_000;    // ns, scaled (spec: 2 ms SET_ADDRESS recovery)
    localparam integer T_ISO_GAP   = 5_000;     // ns between iso transactions (scaled frame)
    localparam integer ISO_LEN     = 192;       // 48 samples x 2 ch x 2 B per 1 ms frame
    localparam [7:0] OTG_CTRL_VAL  = 8'h66;     // DpPulldown | DmPulldown | DrvVbus | DrvVbusExternal

    localparam [7:0] FUNC_FS_HOST  = 8'h45;     // SuspendM=1, OpMode=00, TermSelect=1, XcvrSelect=01 (FS)
    localparam [7:0] FUNC_HS_RESET = 8'h50;     // SuspendM=1, OpMode=10, TermSelect=0, XcvrSelect=00:
                                                // 45 Ohm terminations on -> SE0 (USB3320 host reset)

    // ------------------------------------------------------------ Link-side ULPI BFM
    // A full-speed byte takes ~667 ns = 40 clocks.
    ulpi_link_bfm #(.NXT_TIMEOUT(4000)) u_link (
        .clk(ulpi_clk), .dir(ulpi_dir), .nxt(ulpi_nxt), .data(ulpi_data), .stp(ulpi_stp));

    // ============================================================ host-side state
    reg [7:0] ctl_buf  [0:255];    // control-read data
    reg [7:0] out_buf  [0:255];    // OUT payload (filled by the caller)
    reg [7:0] iso_buf  [0:255];    // last isochronous IN payload
    integer   ctl_n, iso_n;
    integer   errors, checks;
    reg [3:0] rx_pid;              // last received packet
    integer   rx_nbytes;           // bytes incl. PID and CRC
    reg       rx_ok;
    reg       ctl_stalled;         // last control transfer ended with STALL
    integer   max_pkt0;
    reg [10:0] frame_num;

    localparam [3:0] PID_OUT   = `ULPI_PID_OUT;
    localparam [3:0] PID_IN    = `ULPI_PID_IN;
    localparam [3:0] PID_SOF   = `ULPI_PID_SOF;
    localparam [3:0] PID_SETUP = `ULPI_PID_SETUP;
    localparam [3:0] PID_DATA0 = `ULPI_PID_DATA0;
    localparam [3:0] PID_DATA1 = `ULPI_PID_DATA1;
    localparam [3:0] PID_ACK   = `ULPI_PID_ACK;
    localparam [3:0] PID_NAK   = `ULPI_PID_NAK;
    localparam [3:0] PID_STALL = `ULPI_PID_STALL;

    // ------------------------------------------------------------ check helper
    task check(input cond, input [8*64-1:0] msg);
        begin
            checks = checks + 1;
            if (!cond) begin
                errors = errors + 1;
                $display("[%0t] TB ERROR: %0s", $time, msg);
            end else
                $display("[%0t] TB OK   : %0s", $time, msg);
        end
    endtask

    // line levels (volts) at this moment
    task check_line(input real dp_lo, input real dp_hi, input real dm_lo, input real dm_hi,
                    input [8*64-1:0] msg);
        real vp, vm;
        begin
            vp = `AMS_VDP; vm = `AMS_VDM;
            $display("[%0t] line: DP = %0.3f V, DM = %0.3f V", $time, vp, vm);
            check(vp >= dp_lo && vp <= dp_hi && vm >= dm_lo && vm <= dm_hi, msg);
        end
    endtask

    // ------------------------------------------------------------ CRC helpers
    // CRC16 over u_link.tx_buf[0..len-1]
    task crc16_tx(input integer len, output [15:0] crc);
        integer i, j; reg [15:0] c; reg [7:0] b;
        begin
            c = 16'hFFFF;
            for (i = 0; i < len; i = i + 1) begin
                b = u_link.tx_buf[i];
                for (j = 0; j < 8; j = j + 1)
                    if (c[0] ^ b[j]) c = (c >> 1) ^ 16'hA001; else c = c >> 1;
            end
            crc = ~c;
        end
    endtask

    // CRC16 over u_link.rx_buf[first .. first+len-1]
    task crc16_rx(input integer first, input integer len, output [15:0] crc);
        integer i, j; reg [15:0] c; reg [7:0] b;
        begin
            c = 16'hFFFF;
            for (i = first; i < first + len; i = i + 1) begin
                b = u_link.rx_buf[i];
                for (j = 0; j < 8; j = j + 1)
                    if (c[0] ^ b[j]) c = (c >> 1) ^ 16'hA001; else c = c >> 1;
            end
            crc = ~c;
        end
    endtask

    // ------------------------------------------------------------ packet-level host tasks
    // Token packet: 7-bit address + 4-bit endpoint (for SOF the 11 bits are the frame number)
    task host_send_token(input [3:0] pid, input [6:0] addr, input [3:0] ep);
        reg [10:0] d; reg [4:0] c, cr; integer i;
        begin
            d = {ep, addr};
            c = 5'h1F;
            for (i = 0; i < 11; i = i + 1)
                if (c[4] ^ d[i]) c = {c[3:0], 1'b0} ^ 5'h05; else c = {c[3:0], 1'b0};
            c  = ~c;
            cr = {c[0], c[1], c[2], c[3], c[4]};          // transmitted MSB first
            u_link.tx_buf[0] = {ep[0], addr};
            u_link.tx_buf[1] = {cr, ep[3:1]};
            u_link.link_tx_packet(pid, 2);
        end
    endtask

    // Start-of-frame
    task host_sof;
        begin
            host_send_token(PID_SOF, frame_num[6:0], frame_num[10:7]);
            frame_num = frame_num + 11'd1;
        end
    endtask

    // DATA packet: payload already in u_link.tx_buf[0..len-1]; CRC16 appended here
    // (bad_crc = 1 inverts it: a packet the device must drop)
    task host_send_data_crc(input [3:0] pid, input integer len, input bad_crc);
        reg [15:0] crc;
        begin
            crc16_tx(len, crc);
            if (bad_crc) crc = ~crc;
            u_link.tx_buf[len]     = crc[7:0];
            u_link.tx_buf[len + 1] = crc[15:8];
            u_link.link_tx_packet(pid, len + 2);
        end
    endtask

    task host_send_data(input [3:0] pid, input integer len);
        begin host_send_data_crc(pid, len, 1'b0); end
    endtask

    task host_send_handshake(input [3:0] pid);
        begin u_link.link_tx_packet(pid, 0); end
    endtask

    // Wait for one packet from the device; fills rx_pid / rx_nbytes / rx_ok
    task host_wait_pkt_to(input integer timeout, output ok);
        reg got; reg [7:0] b0;
        begin
            u_link.link_wait_rx_packet(timeout, got);
            rx_nbytes = u_link.rx_len;
            b0        = u_link.rx_buf[0];
            rx_pid    = b0[3:0];
            rx_ok     = got && (b0[7:4] == ~b0[3:0]) && !u_link.rx_err_seen;
            ok        = rx_ok;
        end
    endtask

    task host_wait_pkt(output ok);
        begin host_wait_pkt_to(RX_TO, ok); end
    endtask

    // No packet from the device within RX_TO_NONE clocks (isochronous: no
    // handshake, or an endpoint that is not streaming); quiet = 1 if none
    // started (the BFM's own wait would count the timeout as an error)
    task host_expect_silence(output quiet);
        integer start, t;
        begin
            start = u_link.rx_pkt_cnt; t = 0;
            while (u_link.rx_pkt_cnt == start && !u_link.rx_active && t < RX_TO_NONE) begin
                @(posedge ulpi_clk); t = t + 1;
            end
            quiet = (u_link.rx_pkt_cnt == start) && !u_link.rx_active;
        end
    endtask

    // ------------------------------------------------------------ control transfers
    // SETUP stage: SOF, token + DATA0(8 bytes) and ACK check
    task host_setup(input [6:0] addr, input [7:0] bm, input [7:0] br,
                    input [15:0] wv, input [15:0] wi, input [15:0] wl);
        reg ok;
        begin
            host_sof;
            host_send_token(PID_SETUP, addr, 4'd0);
            u_link.tx_buf[0] = bm;        u_link.tx_buf[1] = br;
            u_link.tx_buf[2] = wv[7:0];   u_link.tx_buf[3] = wv[15:8];
            u_link.tx_buf[4] = wi[7:0];   u_link.tx_buf[5] = wi[15:8];
            u_link.tx_buf[6] = wl[7:0];   u_link.tx_buf[7] = wl[15:8];
            host_send_data(PID_DATA0, 8);
            host_wait_pkt(ok);
            check(ok && rx_pid == PID_ACK, "SETUP stage ACKed");
        end
    endtask

    // Control read: SETUP + IN data stage (max_pkt0-byte packets) + OUT status stage.
    // A STALL in the data stage ends the transfer with ctl_stalled = 1; it is an
    // error unless expect_stall.
    task host_ctrl_read_x(input [6:0] addr, input [7:0] bm, input [7:0] br,
                          input [15:0] wv, input [15:0] wi, input [15:0] wl, input expect_stall);
        reg ok, done, tog; reg [15:0] crc; integer tries, n, i;
        begin
            host_setup(addr, bm, br, wv, wi, wl);
            ctl_n = 0; tog = 1'b1; done = 1'b0; tries = 0; ctl_stalled = 1'b0;
            while (!done && tries < 100) begin
                host_send_token(PID_IN, addr, 4'd0);
                host_wait_pkt(ok);
                if (!ok) begin
                    check(1'b0, "data-stage packet received");
                    done = 1'b1;
                end else if (rx_pid == PID_NAK) begin
                    tries = tries + 1;
                end else if (rx_pid == PID_DATA0 || rx_pid == PID_DATA1) begin
                    n = rx_nbytes - 3;                               // minus PID and CRC16
                    crc16_rx(1, n, crc);
                    check({u_link.rx_buf[1 + n + 1], u_link.rx_buf[1 + n]} == crc, "data-stage CRC16");
                    check((rx_pid == PID_DATA1) == tog,                "data-stage DATA toggle");
                    for (i = 0; i < n; i = i + 1) ctl_buf[ctl_n + i] = u_link.rx_buf[1 + i];
                    ctl_n = ctl_n + n;
                    host_send_handshake(PID_ACK);
                    tog = ~tog;
                    if (n < max_pkt0 || ctl_n >= wl) done = 1'b1;
                end else if (rx_pid == PID_STALL) begin
                    ctl_stalled = 1'b1;
                    done = 1'b1;
                end else begin
                    check(1'b0, "unexpected PID in data stage");
                    done = 1'b1;
                end
            end
            if (expect_stall)
                check(ctl_stalled, "data stage STALLed (request not supported)");
            else begin
                check(!ctl_stalled, "data stage not STALLed");
                // status stage: zero-length DATA1 OUT
                host_send_token(PID_OUT, addr, 4'd0);
                host_send_data(PID_DATA1, 0);
                host_wait_pkt(ok);
                check(ok && rx_pid == PID_ACK, "status stage (OUT ZLP) ACKed");
            end
        end
    endtask

    task host_ctrl_read(input [6:0] addr, input [7:0] bm, input [7:0] br,
                        input [15:0] wv, input [15:0] wi, input [15:0] wl);
        begin host_ctrl_read_x(addr, bm, br, wv, wi, wl, 1'b0); end
    endtask

    // IN status stage: zero-length DATA1 (ACKed) or STALL
    task host_status_in(input [6:0] addr, input expect_stall);
        reg ok; integer tries, done;
        begin
            done = 0; tries = 0; ctl_stalled = 1'b0;
            while (!done && tries < 100) begin
                host_send_token(PID_IN, addr, 4'd0);
                host_wait_pkt(ok);
                if (ok && rx_pid == PID_NAK) tries = tries + 1;
                else begin
                    ctl_stalled = ok && rx_pid == PID_STALL;
                    if (expect_stall)
                        check(ctl_stalled, "status stage STALLed (request rejected)");
                    else begin
                        check(ok && rx_pid == PID_DATA1 && rx_nbytes == 3, "status stage (IN ZLP) received");
                        if (ok && rx_pid == PID_DATA1) host_send_handshake(PID_ACK);
                    end
                    done = 1;
                end
            end
        end
    endtask

    // Control transfer without data stage: SETUP + IN status
    task host_ctrl_nodata(input [6:0] addr, input [7:0] bm, input [7:0] br,
                          input [15:0] wv, input [15:0] wi);
        begin
            host_setup(addr, bm, br, wv, wi, 16'd0);
            host_status_in(addr, 1'b0);
        end
    endtask

    // Control write: SETUP + OUT data stage (DATA1, out_buf[0..len-1], len <= 64) + IN status
    task host_ctrl_write(input [6:0] addr, input [7:0] bm, input [7:0] br,
                         input [15:0] wv, input [15:0] wi, input integer len, input expect_stall);
        reg ok; integer i;
        begin
            host_setup(addr, bm, br, wv, wi, len[15:0]);
            host_send_token(PID_OUT, addr, 4'd0);
            for (i = 0; i < len; i = i + 1) u_link.tx_buf[i] = out_buf[i];   // after the token (tx_buf is shared)
            host_send_data(PID_DATA1, len);
            host_wait_pkt(ok);
            check(ok && rx_pid == PID_ACK, "control-write data stage ACKed");
            host_status_in(addr, expect_stall);
        end
    endtask

    // ------------------------------------------------------------ isochronous transfers
    // One frame: SOF + IN token on ep; a DATA0 of up to ISO_LEN bytes lands in
    // iso_buf (no handshake: isochronous).  got = 0 when the device stays silent.
    task host_iso_in(input [6:0] addr, input [3:0] ep, output got);
        reg ok; reg [15:0] crc; integer n, i;
        begin
            host_sof;
            host_send_token(PID_IN, addr, ep);
            host_wait_pkt(ok);
            got = 1'b0; iso_n = 0;
            if (ok && rx_pid == PID_DATA0) begin
                n = rx_nbytes - 3;
                crc16_rx(1, n, crc);
                check({u_link.rx_buf[1 + n + 1], u_link.rx_buf[1 + n]} == crc, "iso IN CRC16");
                for (i = 0; i < n; i = i + 1) iso_buf[i] = u_link.rx_buf[1 + i];
                iso_n = n; got = 1'b1;
            end else
                check(1'b0, "iso IN: DATA0 packet received");
            #(T_ISO_GAP);
        end
    endtask

    // IN token that must get no response (endpoint not streaming)
    task host_iso_in_silent(input [6:0] addr, input [3:0] ep);
        reg ok;
        begin
            host_sof;
            host_send_token(PID_IN, addr, ep);
            host_expect_silence(ok);
            check(ok, "iso IN without active alternate setting: no response");
            #(T_ISO_GAP);
        end
    endtask

    // One frame: SOF + OUT token + DATA0 of len bytes from out_buf, no handshake;
    // the next packet on the bus must not be a device response.
    task host_iso_out(input [6:0] addr, input [3:0] ep, input integer len, input bad_crc);
        reg ok; integer i;
        begin
            host_sof;
            host_send_token(PID_OUT, addr, ep);
            for (i = 0; i < len; i = i + 1) u_link.tx_buf[i] = out_buf[i];
            host_send_data_crc(PID_DATA0, len, bad_crc);
            host_expect_silence(ok);
            check(ok, "iso OUT: no handshake from the device");
            #(T_ISO_GAP);
        end
    endtask

    // ------------------------------------------------------------ port-level tasks
    // Wait for the device attach; returns 1 for low-speed (idle D- high), 2 for full-speed (idle D+ high)
    task host_wait_attach(output integer speed);
        reg [7:0] r; integer n;
        begin
            speed = 0; n = 0;
            while (speed == 0 && n < 2000) begin
                u_link.link_reg_read(`ULPI_REG_DEBUG, r);          // Debug register [1:0] = LineState
                if (r[1:0] == 2'b10)      speed = 1;
                else if (r[1:0] == 2'b01) speed = 2;
                else #(2_000);
                n = n + 1;
            end
        end
    endtask

    // Bus reset by the 45 Ohm HS terminations of the host PHY (as ams_msc_seq.vh)
    task host_bus_reset;
        reg [7:0] r;
        begin
            u_link.link_reg_write(`ULPI_REG_FUNC_CTRL, FUNC_HS_RESET);
            #(T_RESET / 2);
            check_line(-0.1, 0.3, -0.1, 0.3, "line SE0 during reset");
            #(T_RESET / 2);
            u_link.link_reg_write(`ULPI_REG_FUNC_CTRL, FUNC_FS_HOST);
            #(T_RECOVERY);
            u_link.link_reg_read(`ULPI_REG_DEBUG, r);
            check(r[1:0] == 2'b01, "LineState J (FS) after reset");
            check_line(2.7, 3.4, -0.1, 0.3, "line FS idle (J) after reset");
        end
    endtask

    // ------------------------------------------------------------ descriptor helpers
    // UTF-16LE string descriptor in ctl_buf against an ASCII string of n characters
    function str_ok(input [8*24-1:0] s, input integer n);
        integer i; reg ok_v; reg [7:0] ch;
        begin
            ok_v = (ctl_n == 2 + 2 * n) && ctl_buf[0] == 2 + 2 * n && ctl_buf[1] == 8'h03;
            for (i = 0; i < n; i = i + 1) begin
                ch = s >> (8 * (n - 1 - i));
                if (ctl_buf[2 + 2 * i] != ch || ctl_buf[3 + 2 * i] != 8'h00) ok_v = 1'b0;
            end
            str_ok = ok_v;
        end
    endfunction

    // ============================================================ main sequence
    integer speed, wtotal, i, p, n_if, n_ep, n_fmt, n_as_gen, bad;
    reg [7:0] rd;
    reg got;
    reg ep81_ok, ep01_ok, fmt_ok;

    initial begin
        errors = 0; checks = 0; ctl_n = 0; iso_n = 0; max_pkt0 = 8;
        frame_num = 11'd0; ctl_stalled = 1'b0;

        // ---- 1. power-up and PHY identification -----------------------------------
        #(100);    por_n  = 1'b1;
        #(1_000);  resetb = 1'b1;
        repeat (200) @(posedge ulpi_clk);
        $display("1. PHY identification");
        u_link.link_check_reg(`ULPI_REG_VENDOR_ID_LOW,  8'h24, 8'hFF);   // Microchip 0x0424
        u_link.link_check_reg(`ULPI_REG_VENDOR_ID_HIGH, 8'h04, 8'hFF);
        u_link.link_check_reg(`ULPI_REG_PRODUCT_ID_LOW, 8'h07, 8'hFF);   // USB3320 = 0x0007
        u_link.link_check_reg(`ULPI_REG_PRODUCT_ID_HIGH,8'h00, 8'hFF);
        u_link.link_reg_write(`ULPI_REG_SCRATCH, 8'h5A);
        u_link.link_check_reg(`ULPI_REG_SCRATCH, 8'h5A, 8'hFF);

        // ---- 2. host configuration, wait for attach --------------------------------
        $display("2. host mode, attach");
        u_link.link_reg_write(`ULPI_REG_OTG_CTRL,  OTG_CTRL_VAL);
        u_link.link_reg_write(`ULPI_REG_FUNC_CTRL, FUNC_FS_HOST);
        u_link.link_reg_read(`ULPI_REG_DEBUG, rd);
        check(rd[1:0] == 2'b00, "LineState SE0 before attach");
        host_wait_attach(speed);
        check(speed == 2, "full-speed device attached");
        #(T_DEBOUNCE);
        u_link.link_reg_read(`ULPI_REG_DEBUG, rd);
        check(rd[1:0] == 2'b01, "attach stable after debounce (J state)");
        check_line(2.7, 3.4, -0.1, 0.3, "line: DP pulled up, DM low");

        // ---- 3. bus reset ----------------------------------------------------------------
        $display("3. bus reset");
        host_bus_reset;

        // ---- 4. enumeration ---------------------------------------------------------------
        $display("4. GET_DESCRIPTOR(device, 8) at address 0");
        host_ctrl_read(7'd0, 8'h80, 8'h06, 16'h0100, 16'h0000, 16'd8);
        check(ctl_n == 8,               "device descriptor: 8 bytes");
        check(ctl_buf[1] == 8'h01,      "descriptor type = DEVICE");
        max_pkt0 = ctl_buf[7];
        check(max_pkt0 == 64,           "bMaxPacketSize0 = 64");

        $display("4. SET_ADDRESS(%0d)", DEV_ADDR);
        host_ctrl_nodata(7'd0, 8'h00, 8'h05, {9'd0, DEV_ADDR}, 16'h0000);
        #(T_SETADDR);

        $display("4. GET_DESCRIPTOR(device, 18)");
        host_ctrl_read(DEV_ADDR, 8'h80, 8'h06, 16'h0100, 16'h0000, 16'd18);
        check(ctl_n == 18,                              "device descriptor: 18 bytes");
        check({ctl_buf[3], ctl_buf[2]}   == 16'h0200,   "bcdUSB = 2.00");
        check(ctl_buf[4] == 8'h00,                      "bDeviceClass = 0 (class in interface)");
        check({ctl_buf[9], ctl_buf[8]}   == 16'h1234,   "idVendor  = 0x1234");
        check({ctl_buf[11], ctl_buf[10]} == 16'h5682,   "idProduct = 0x5682");
        check(ctl_buf[14] == 8'h01 && ctl_buf[15] == 8'h02, "iManufacturer 1, iProduct 2");
        check(ctl_buf[17] == 8'h01,                     "bNumConfigurations = 1");

        $display("4. GET_DESCRIPTOR(device qualifier): full-speed only -> STALL");
        host_ctrl_read_x(DEV_ADDR, 8'h80, 8'h06, 16'h0600, 16'h0000, 16'd10, 1'b1);

        $display("4. GET_DESCRIPTOR(configuration, 9 / total)");
        host_ctrl_read(DEV_ADDR, 8'h80, 8'h06, 16'h0200, 16'h0000, 16'd9);
        wtotal = {ctl_buf[3], ctl_buf[2]};
        check(wtotal == 184,                 "wTotalLength = 184");
        check(ctl_buf[4] == 8'd3,            "bNumInterfaces = 3");
        host_ctrl_read(DEV_ADDR, 8'h80, 8'h06, 16'h0200, 16'h0000, wtotal);
        check(ctl_n == 184,                  "configuration descriptor: 184 bytes (3 packets)");
        check(ctl_buf[7] == 8'h80 && ctl_buf[8] == 8'hFA, "bus powered, 500 mA");
        // walk the descriptors
        n_if = 0; n_ep = 0; n_fmt = 0; n_as_gen = 0; p = 0;
        ep81_ok = 1'b0; ep01_ok = 1'b0; fmt_ok = 1'b1;
        while (p < ctl_n && ctl_buf[p] != 0) begin
            if (ctl_buf[p + 1] == 8'h04) begin
                n_if = n_if + 1;
                if (ctl_buf[p + 5] != 8'h01) fmt_ok = 1'b0;                          // class Audio
            end else if (ctl_buf[p + 1] == 8'h05) begin
                n_ep = n_ep + 1;
                if (ctl_buf[p + 2] == 8'h81 && ctl_buf[p + 3] == 8'h05 && ctl_buf[p + 4] == 8'hC0 && ctl_buf[p + 5] == 8'h00)
                    ep81_ok = 1'b1;
                if (ctl_buf[p + 2] == 8'h01 && ctl_buf[p + 3] == 8'h09 && ctl_buf[p + 4] == 8'hC0 && ctl_buf[p + 5] == 8'h00)
                    ep01_ok = 1'b1;
            end else if (ctl_buf[p + 1] == 8'h24 && ctl_buf[p + 2] == 8'h02 && ctl_buf[p] == 8'd11) begin
                n_fmt = n_fmt + 1;                                                     // FORMAT_TYPE (AS)
                if (!(ctl_buf[p + 3] == 8'h01 && ctl_buf[p + 4] == 8'd2 && ctl_buf[p + 5] == 8'd2 &&
                      ctl_buf[p + 6] == 8'd16 && {ctl_buf[p + 10], ctl_buf[p + 9], ctl_buf[p + 8]} == 24'd48000))
                    fmt_ok = 1'b0;
            end else if (ctl_buf[p + 1] == 8'h24 && ctl_buf[p + 2] == 8'h01 && ctl_buf[p] == 8'd7)
                n_as_gen = n_as_gen + 1;
            p = p + ctl_buf[p];
        end
        check(p == 184,                      "descriptor chain ends at wTotalLength");
        check(n_if == 5,                     "5 interface descriptors (IF0, IF1 alt 0/1, IF2 alt 0/1)");
        check(ctl_buf[9 + 5] == 8'h01 && ctl_buf[9 + 6] == 8'h01, "IF0: Audio / AudioControl");
        check(n_ep == 2,                     "2 endpoint descriptors");
        check(ep81_ok,                       "EP 81h isochronous async IN, 192 B");
        check(ep01_ok,                       "EP 01h isochronous adaptive OUT, 192 B");
        check(n_as_gen == 2 && n_fmt == 2,   "2 AS_GENERAL + 2 FORMAT_TYPE descriptors");
        check(fmt_ok,                        "all interfaces class Audio; Type I PCM 2 ch 16 bit 48 kHz");

        $display("4. string descriptors");
        host_ctrl_read(DEV_ADDR, 8'h80, 8'h06, 16'h0300, 16'h0000, 16'd255);
        check(ctl_n == 4 && ctl_buf[0] == 8'd4 && ctl_buf[1] == 8'h03 && ctl_buf[2] == 8'h09 && ctl_buf[3] == 8'h04,
              "string 0: LANGID 0x0409");
        host_ctrl_read(DEV_ADDR, 8'h80, 8'h06, 16'h0301, 16'h0409, 16'd255);
        check(str_ok("ACME", 4),             "string 1: 'ACME'");
        host_ctrl_read(DEV_ADDR, 8'h80, 8'h06, 16'h0302, 16'h0409, 16'd255);
        check(str_ok("VA FS Audio 2x2", 15), "string 2: 'VA FS Audio 2x2'");

        // ---- 5. configuration and interfaces ------------------------------------------------
        $display("5. GET_STATUS, SET / GET_CONFIGURATION, SET / GET_INTERFACE");
        host_ctrl_read(DEV_ADDR, 8'h80, 8'h00, 16'h0000, 16'h0000, 16'd2);
        check(ctl_n == 2 && ctl_buf[0] == 8'h00 && ctl_buf[1] == 8'h00, "GET_STATUS(device) = 0000h");
        host_ctrl_read(DEV_ADDR, 8'h80, 8'h08, 16'h0000, 16'h0000, 16'd1);
        check(ctl_n == 1 && ctl_buf[0] == 8'h00, "GET_CONFIGURATION = 0 (address state)");
        host_ctrl_nodata(DEV_ADDR, 8'h00, 8'h09, 16'h0001, 16'h0000);
        host_ctrl_read(DEV_ADDR, 8'h80, 8'h08, 16'h0000, 16'h0000, 16'd1);
        check(ctl_n == 1 && ctl_buf[0] == 8'h01, "GET_CONFIGURATION = 1");
        host_ctrl_nodata(DEV_ADDR, 8'h01, 8'h0B, 16'h0001, 16'h0001);   // IF1 (capture) alt 1
        host_ctrl_nodata(DEV_ADDR, 8'h01, 8'h0B, 16'h0001, 16'h0002);   // IF2 (playback) alt 1
        host_ctrl_read(DEV_ADDR, 8'h81, 8'h0A, 16'h0000, 16'h0001, 16'd1);
        check(ctl_n == 1 && ctl_buf[0] == 8'h01, "GET_INTERFACE(1) = alt 1");
        host_ctrl_read(DEV_ADDR, 8'h81, 8'h0A, 16'h0000, 16'h0002, 16'd1);
        check(ctl_n == 1 && ctl_buf[0] == 8'h01, "GET_INTERFACE(2) = alt 1");

        // ---- 6. Audio Class requests ----------------------------------------------------------
        $display("6. UAC1: sampling frequency, mute");
        out_buf[0] = 8'h80; out_buf[1] = 8'hBB; out_buf[2] = 8'h00;              // 48000
        host_ctrl_write(DEV_ADDR, 8'h22, 8'h01, 16'h0100, 16'h0081, 3, 1'b0);    // SET_CUR EP 81h
        host_ctrl_read(DEV_ADDR, 8'hA2, 8'h81, 16'h0100, 16'h0081, 16'd3);       // GET_CUR EP 81h
        check(ctl_n == 3 && {ctl_buf[2], ctl_buf[1], ctl_buf[0]} == 24'd48000, "GET_CUR sampling frequency EP 81h = 48000 Hz");
        out_buf[0] = 8'h44; out_buf[1] = 8'hAC; out_buf[2] = 8'h00;              // 44100: not supported
        host_ctrl_write(DEV_ADDR, 8'h22, 8'h01, 16'h0100, 16'h0001, 3, 1'b1);    // SET_CUR EP 01h -> STALL
        host_ctrl_read(DEV_ADDR, 8'hA2, 8'h81, 16'h0100, 16'h0001, 16'd3);       // GET_CUR EP 01h
        check(ctl_n == 3 && {ctl_buf[2], ctl_buf[1], ctl_buf[0]} == 24'd48000, "GET_CUR sampling frequency EP 01h still 48000 Hz");
        out_buf[0] = 8'h01;
        host_ctrl_write(DEV_ADDR, 8'h21, 8'h01, 16'h0100, 16'h0200, 1, 1'b0);    // SET_CUR mute FU2 = 1
        host_ctrl_read(DEV_ADDR, 8'hA1, 8'h81, 16'h0100, 16'h0200, 16'd1);
        check(ctl_n == 1 && ctl_buf[0] == 8'h01, "GET_CUR mute = 1");
        out_buf[0] = 8'h00;
        host_ctrl_write(DEV_ADDR, 8'h21, 8'h01, 16'h0100, 16'h0200, 1, 1'b0);    // mute = 0
        host_ctrl_read(DEV_ADDR, 8'hA1, 8'h81, 16'h0100, 16'h0200, 16'd1);
        check(ctl_n == 1 && ctl_buf[0] == 8'h00, "GET_CUR mute = 0");

        // ---- 7. isochronous streaming --------------------------------------------------------
        $display("7. isochronous capture: 3 frames on EP1 IN");
        for (i = 0; i < 3; i = i + 1) begin
            host_iso_in(DEV_ADDR, 4'd1, got);
            bad = 0;
            for (p = 0; p < ISO_LEN; p = p + 1) if (iso_buf[p] !== ((p + i) & 255)) bad = bad + 1;
            check(got && iso_n == ISO_LEN && bad == 0, "iso IN: 192 B, DATA0, pattern (n + seq)");
        end

        $display("7. isochronous playback: EP1 OUT, loopback on EP1 IN");
        for (p = 0; p < ISO_LEN / 4; p = p + 1) begin                            // stereo 16-bit LE ramp
            out_buf[4 * p]     = (p * 683) & 255;        out_buf[4 * p + 1] = ((p * 683) >> 8) & 255;   // left
            out_buf[4 * p + 2] = (-(p * 683)) & 255;     out_buf[4 * p + 3] = ((-(p * 683)) >> 8) & 255; // right
        end
        host_iso_out(DEV_ADDR, 4'd1, ISO_LEN, 1'b0);
        host_iso_in(DEV_ADDR, 4'd1, got);
        bad = 0;
        for (p = 0; p < ISO_LEN; p = p + 1) if (iso_buf[p] !== out_buf[p]) bad = bad + 1;
        check(got && iso_n == ISO_LEN && bad == 0, "iso loopback: OUT payload returned unchanged");

        $display("7. isochronous OUT with a corrupted CRC16: dropped");
        for (p = 0; p < ISO_LEN; p = p + 1) out_buf[p] = 8'hC3;
        host_iso_out(DEV_ADDR, 4'd1, ISO_LEN, 1'b1);
        host_iso_in(DEV_ADDR, 4'd1, got);
        bad = 0;
        for (p = 0; p < ISO_LEN; p = p + 1) if (iso_buf[p] !== ((p + 4) & 255)) bad = bad + 1;
        check(got && iso_n == ISO_LEN && bad == 0, "iso IN after bad OUT: pattern (seq 4), not the dropped data");

        $display("7. SET_INTERFACE(1, 0): capture stopped");
        host_ctrl_nodata(DEV_ADDR, 8'h01, 8'h0B, 16'h0000, 16'h0001);
        host_iso_in_silent(DEV_ADDR, 4'd1);

        // ---- 8. verdict ----------------------------------------------------------------------------
        errors = errors + u_link.err_cnt;
        $display("%0d checks, %0d Link BFM errors, %0d RXCMDs, %0d packets received, %0d TX CMDs retried",
                 checks, u_link.err_cnt, u_link.rxcmd_cnt, u_link.rx_pkt_cnt, u_link.cmd_retry_cnt);
        if (errors == 0) $display("TEST PASSED");
        else             $display("TEST FAILED: %0d error(s)", errors);
        $finish;
    end

    // watchdog
    initial begin
        #(20_000_000);                                  // 20 ms of simulated time
        $display("TEST FAILED: timeout");
        $finish;
    end

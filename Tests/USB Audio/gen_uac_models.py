#!/usr/bin/env python3
"""gen_uac_models.py - writes the two device models of the USB audio test
from one protocol engine, so they cannot drift apart:

  usb_fs_uac.va   Verilog-A (Spectre AMS: AFE/ams/tb_ams_uac.vams)
  fs_uac_bm.v     event-driven Icarus port (tb_ams_uac_shadow.v)

The engine text below is Verilog-A; the Icarus port is made from it by the
same substitutions that made Tests/USB mass-storage device/fs_msc_bm.v from
usb_fs_msc.va ($strobe -> $display, $abstime -> abstime(0), V(dp) / V(dm) ->
the real line voltages of afe_line_bm, %d -> %0d).  Edit the engine here and
re-run:   python3 "Tests/USB Audio/gen_uac_models.py"
"""
import os

HERE = os.path.dirname(os.path.abspath(__file__))

# ----------------------------------------------------------------------------
# descriptors (UAC1, 2 in / 2 out, 16 bit, 48 kHz; layout of the draft in old/)
# ----------------------------------------------------------------------------
VID, PID = 0x1234, 0x5682
dev = [18, 1, 0x00, 0x02, 0, 0, 0, 64, VID & 255, VID >> 8, PID & 255, PID >> 8,
       0x00, 0x01, 1, 2, 0, 1]

def as_if(ifn, term, epa, epattr):
    return ([9, 4, ifn, 0, 0, 1, 2, 0, 0] +                  # alt 0: no endpoint
            [9, 4, ifn, 1, 1, 1, 2, 0, 0] +                  # alt 1: one iso endpoint
            [7, 0x24, 1, term, 1, 1, 0] +                    # AS_GENERAL, PCM
            [11, 0x24, 2, 1, 2, 2, 16, 1, 0x80, 0xBB, 0x00] +  # FORMAT_TYPE_I 2 ch 16 bit 48 kHz
            [9, 5, epa, epattr, 0xC0, 0x00, 1, 0, 0] +       # iso endpoint, 192 bytes, 1 ms
            [7, 0x25, 1, 1, 0, 0, 0])                        # CS endpoint: sampling-frequency control

ac = ([12, 0x24, 2, 1, 0x01, 0x02, 0, 2, 3, 0, 0, 0] +   # IT1 microphone, 2 ch
      [10, 0x24, 6, 2, 1, 1, 0x01, 0, 0, 0] +            # FU2 master mute
      [9, 0x24, 3, 3, 0x01, 0x01, 0, 2, 0] +             # OT3 USB streaming (capture)
      [12, 0x24, 2, 4, 0x01, 0x01, 0, 2, 3, 0, 0, 0] +   # IT4 USB streaming (playback)
      [9, 0x24, 3, 5, 0x02, 0x03, 0, 4, 0])              # OT5 headphones
ac_len = 10 + len(ac)
ac = [10, 0x24, 1, 0x00, 0x01, ac_len & 255, ac_len >> 8, 2, 1, 2] + ac   # AC header, IF1 + IF2
cfg = ([9, 2, 0, 0, 3, 1, 0, 0x80, 0xFA] +
       [9, 4, 0, 0, 0, 1, 1, 0, 0] + ac +                 # IF0 AudioControl
       as_if(1, 3, 0x81, 0x05) +                         # IF1 capture,  EP1 IN,  async
       as_if(2, 4, 0x01, 0x09))                          # IF2 playback, EP1 OUT, adaptive
cfg[2], cfg[3] = len(cfg) & 255, len(cfg) >> 8
assert len(cfg) == 184

def sdesc(s):
    b = [2 + 2 * len(s), 3]
    for ch in s:
        b += [ord(ch), 0]
    return b
STR1, STR2 = "ACME", "VA FS Audio 2x2"
strs = [4, 3, 0x09, 0x04]
s1_off = len(strs); strs += sdesc(STR1)
s2_off = len(strs); strs += sdesc(STR2)

def table(name, data, per=12):
    out = []
    for i in range(0, len(data), per):
        out.append("  ".join(f"{name}[{j}]={data[j]};" for j in range(i, min(i + per, len(data)))))
    return out

INIT_TABLES = (["// Device descriptor: USB 2.00, class in interface, EP0 = 64 bytes, "
                f"VID 0x{VID:04X}, PID 0x{PID:04X}, iManufacturer 1, iProduct 2"] +
               table("dev_desc", dev) +
               ["// Configuration: IF0 AudioControl (IT1 mic -> FU2 mute -> OT3 USB; IT4 USB -> OT5",
                "// headphones), IF1 capture (alt 1: EP1 IN iso async 192 B), IF2 playback (alt 1:",
                f"// EP1 OUT iso adaptive 192 B); 2 ch, 16 bit, 48 kHz; {len(cfg)} bytes"] +
               table("cfg_desc", cfg) +
               [f'// Strings: 0 = LANGID 0x0409, 1 = "{STR1}" (offset {s1_off}), 2 = "{STR2}" (offset {s2_off})'] +
               table("str_desc", strs))

# ----------------------------------------------------------------------------
# protocol engine (Verilog-A text)
# ----------------------------------------------------------------------------
ENGINE = r"""
// line state: 0 = SE0, 1 = J, 2 = K, 3 = SE1
dpv = (V(dp) > vth) ? 1 : 0;
dmv = (V(dm) > vth) ? 1 : 0;
if (dpv == 0 && dmv == 0)      st = 0;
else if (dpv == 1 && dmv == 0) st = 1;
else if (dpv == 0 && dmv == 1) st = 2;
else                           st = 3;

// ---------------------------------------------------------- receiver
if (attached == 1 && tx_on == 0) begin

  if (rx_state == 0) begin                                   // idle
    if (st == 0) begin
      se0_cnt = se0_cnt + 1;
      if (se0_cnt == rst_ticks) begin                        // bus reset
        dev_addr = 0; addr_pend = 0; configured = 0; cfg_val = 0; ctl_stage = 0; expect_k = 0;
        in_tog = 1; alt1 = 0; alt2 = 0; lb_valid = 0;
        $strobe("[uac] %e s: USB bus reset detected", $abstime);
      end
    end else begin
      se0_cnt = 0;
    end
    if (st == 2 && prev_st == 1) begin                       // J -> K : start of SYNC
      rx_state = 1; cnt = 0; samp_prev = 1;
      ones = 0; bitpos = 0; curbyte = 0; nb = 0;
    end

  end else if (rx_state == 1 || rx_state == 2) begin         // SYNC / packet body
    if (st != prev_st) cnt = 0; else cnt = cnt + 1;
    if (cnt >= 8) cnt = 0;

    if (cnt == 4) begin                                      // centre of a bit
      if (st == 0) begin
        if (rx_state == 2) begin                             // ------- EOP: process packet
          pid = rxbuf[0] & 15;
          chk = (rxbuf[0] >> 4) & 15;
          if (nb >= 1 && bitpos == 0 && chk == (15 - pid)) begin

            if (pid == 13 || pid == 9 || pid == 1) begin     // SETUP / IN / OUT token
              if (nb == 3) begin
                a = rxbuf[1] & 127;
                e = ((rxbuf[1] >> 7) & 1) | ((rxbuf[2] & 7) << 1);
                expect_k = 0;
                if (a == dev_addr) begin
                  if (pid == 13) begin
                    expect_k = 1;                            // SETUP -> DATA0 follows
                  end else if (pid == 1) begin
                    expect_k = 2; expect_ep = e;             // OUT   -> DATA follows
                  end else begin                             // IN -> respond now
                    tx_nd = 0; last_kind = 0; tx_pid = 10;   // default: NAK
                    tx_req = 1;
                    if (e == 0) begin
                      if (ctl_stage == 1) begin              // control read, data stage
                        n = in_len - in_off;
                        if (n > 64) n = 64;
                        for (i = 0; i < n; i = i + 1) begin
                          k = in_off + i;
                          if (in_src == 1)      txd[i] = dev_desc[k];
                          else if (in_src == 2) txd[i] = cfg_desc[k];
                          else if (in_src == 3) txd[i] = str_desc[in_base + k];
                          else                  txd[i] = ctlb[k];
                        end
                        tx_pid = (in_tog == 1) ? 11 : 3;
                        tx_nd = n; last_len = n; last_kind = 1;
                      end else if (ctl_stage == 2) begin     // status stage of a request without IN data
                        tx_pid = 11; last_kind = 2;          // zero-length DATA1
                      end else if (ctl_stage == 9) begin
                        tx_pid = 14;                         // STALL
                      end
                    end else if (e == 1) begin               // isochronous IN (capture)
                      if (configured == 1 && alt1 == 1) begin
                        if (lb_valid == 1) begin             // loopback of the last OUT packet
                          n = lb_len;
                          for (i = 0; i < n; i = i + 1) txd[i] = lbuf[i];
                          lb_valid = 0;
                        end else begin                       // test pattern
                          n = 192;
                          for (i = 0; i < n; i = i + 1) txd[i] = (i + iso_seq) & 255;
                        end
                        tx_pid = 3; tx_nd = n; last_kind = 0; // DATA0, no handshake follows
                        iso_in_cnt = iso_in_cnt + 1;
                        iso_seq = (iso_seq + 1) & 255;
                      end else begin
                        tx_req = 0;                          // no active alternate setting: no response
                      end
                    end else begin
                      tx_pid = 14;                           // no such endpoint
                    end
                  end
                end
              end

            end else if (pid == 3 || pid == 11) begin        // DATA0 / DATA1 from host
              n = nb - 3;                                    // payload bytes
              crc_ok = 0;
              if (n >= 0) begin
                c = 65535;
                for (i = 1; i <= n; i = i + 1) c = crc16_byte(c, rxbuf[i]);
                c = c ^ 65535;
                if (c == (rxbuf[n + 1] | (rxbuf[n + 2] << 8))) crc_ok = 1;
              end
              if (expect_k == 1 && nb == 11 && crc_ok == 1) begin   // SETUP data: 8 bytes + CRC16
                bm = rxbuf[1]; br = rxbuf[2];
                wv = rxbuf[3] | (rxbuf[4] << 8);
                wi = rxbuf[5] | (rxbuf[6] << 8);
                wl = rxbuf[7] | (rxbuf[8] << 8);
                $strobe("[uac] %e s: SETUP bm=0x%h br=0x%h wValue=0x%h wIndex=0x%h wLength=%d",
                        $abstime, bm, br, wv, wi, wl);
                ctl_stage = 9; in_off = 0; in_tog = 1; in_len = 0; in_src = 0; in_base = 0;
                req_wl = wl; set_kind = 0;
                t = wv >> 8;
                if (bm == 128 && br == 6) begin              // GET_DESCRIPTOR
                  if (t == 1)      begin in_src = 1; in_len = 18;  ctl_stage = 1; end
                  else if (t == 2) begin in_src = 2; in_len = 184; ctl_stage = 1; end
                  else if (t == 3) begin                     // string
                    if ((wv & 255) == 0)      begin in_base = 0;  in_src = 3; end
                    else if ((wv & 255) == 1) begin in_base = s1_off; in_src = 3; end
                    else if ((wv & 255) == 2) begin in_base = s2_off; in_src = 3; end
                    if (in_src == 3) begin in_len = str_desc[in_base]; ctl_stage = 1; end
                  end                                        // others (device qualifier): STALL
                end else if ((bm == 128 || bm == 129 || bm == 130) && br == 0) begin   // GET_STATUS
                  ctlb[0] = 0; ctlb[1] = 0; in_src = 4; in_len = 2; ctl_stage = 1;
                end else if (bm == 128 && br == 8) begin     // GET_CONFIGURATION
                  ctlb[0] = cfg_val; in_src = 4; in_len = 1; ctl_stage = 1;
                end else if (bm == 0 && br == 5) begin       // SET_ADDRESS
                  pend_addr = wv & 127; addr_pend = 1; ctl_stage = 2;
                end else if (bm == 0 && br == 9) begin       // SET_CONFIGURATION
                  if ((wv & 255) <= 1) begin
                    cfg_val = wv & 255; configured = cfg_val;
                    alt1 = 0; alt2 = 0; lb_valid = 0; ctl_stage = 2;
                  end
                end else if ((bm == 0 || bm == 2) && (br == 1 || br == 3)) begin   // CLEAR / SET_FEATURE
                  ctl_stage = 2;
                end else if (bm == 1 && br == 11) begin      // SET_INTERFACE
                  if (configured == 1 && wi == 0 && wv == 0) ctl_stage = 2;
                  else if (configured == 1 && wi == 1 && wv <= 1) begin alt1 = wv; ctl_stage = 2; end
                  else if (configured == 1 && wi == 2 && wv <= 1) begin alt2 = wv; lb_valid = 0; ctl_stage = 2; end
                  if (ctl_stage == 2)
                    $strobe("[uac] %e s: interface %d alternate setting %d", $abstime, wi, wv);
                end else if (bm == 129 && br == 10) begin    // GET_INTERFACE
                  if (configured == 1 && wi <= 2) begin
                    if (wi == 1)      ctlb[0] = alt1;
                    else if (wi == 2) ctlb[0] = alt2;
                    else              ctlb[0] = 0;
                    in_src = 4; in_len = 1; ctl_stage = 1;
                  end
                end else if (bm == 34 && br == 1 && wv == 256 && (wi == 129 || wi == 1) && wl == 3) begin
                  set_kind = (wi == 129) ? 1 : 2; ctl_stage = 4;       // UAC SET_CUR sampling frequency
                end else if (bm == 162 && br == 129 && wv == 256 && (wi == 129 || wi == 1)) begin
                  f = (wi == 129) ? freq_in : freq_out;                // UAC GET_CUR sampling frequency
                  ctlb[0] = f & 255; ctlb[1] = (f >> 8) & 255; ctlb[2] = (f >> 16) & 255;
                  in_src = 4; in_len = 3; ctl_stage = 1;
                end else if (bm == 33 && br == 1 && wv == 256 && wi == 512 && wl == 1) begin
                  set_kind = 3; ctl_stage = 4;                         // UAC SET_CUR mute (FU2)
                end else if (bm == 161 && br == 129 && wv == 256 && wi == 512) begin
                  ctlb[0] = mute; in_src = 4; in_len = 1; ctl_stage = 1;   // UAC GET_CUR mute
                end
                if (ctl_stage == 1 && in_len > wl) in_len = wl;
                tx_pid = 2; tx_nd = 0; last_kind = 0; tx_req = 1;   // ACK the SETUP
                expect_k = 0;
              end else if (expect_k == 2) begin              // OUT data
                if (expect_ep == 0) begin                    // control OUT
                  tx_nd = 0; last_kind = 0; tx_pid = 2; tx_req = 1;
                  if (ctl_stage == 9) tx_pid = 14;
                  else if (ctl_stage == 3) ctl_stage = 0;    // status stage of a control read
                  else if (ctl_stage == 4) begin             // data stage of a control write
                    if (crc_ok == 1 && n == req_wl) begin
                      if (set_kind == 1 || set_kind == 2) begin
                        f = rxbuf[1] | (rxbuf[2] << 8) | (rxbuf[3] << 16);
                        if (f == 48000) begin
                          if (set_kind == 1) freq_in = f; else freq_out = f;
                          ctl_stage = 2;
                        end else begin
                          ctl_stage = 9;                     // unsupported rate: STALL the status stage
                        end
                        if (ctl_stage == 9)
                          $strobe("[uac] %e s: SET_CUR sampling frequency %d Hz rejected", $abstime, f);
                        else
                          $strobe("[uac] %e s: SET_CUR sampling frequency %d Hz", $abstime, f);
                      end else begin
                        mute = rxbuf[1] & 1; ctl_stage = 2;
                        $strobe("[uac] %e s: SET_CUR mute = %d", $abstime, mute);
                      end
                    end else begin
                      tx_pid = 10;                           // corrupted: NAK, host repeats
                    end
                  end
                end else if (expect_ep == 1 && configured == 1 && alt2 == 1) begin  // isochronous OUT
                  tx_req = 0;                                // no handshake
                  if (crc_ok == 1 && n <= 192) begin
                    for (i = 0; i < n; i = i + 1) lbuf[i] = rxbuf[1 + i];
                    lb_len = n; lb_valid = 1;
                    iso_out_cnt = iso_out_cnt + 1;
                    iso_out_bytes = iso_out_bytes + n;
                    $strobe("[uac] %e s: isochronous OUT packet %d: %d bytes", $abstime, iso_out_cnt, n);
                  end else begin
                    iso_crc_err = iso_crc_err + 1;
                    $strobe("[uac] %e s: isochronous OUT packet with bad CRC16 dropped", $abstime);
                  end
                end else begin
                  tx_nd = 0; last_kind = 0; tx_pid = 14; tx_req = 1;   // no such endpoint
                end
                expect_k = 0;
              end

            end else if (pid == 2) begin                     // ACK from host
              if (last_kind == 1) begin
                in_off = in_off + last_len;
                in_tog = 1 - in_tog;
                if (in_off >= in_len && !(last_len == 64 && in_len < req_wl)) ctl_stage = 3;
              end else if (last_kind == 2) begin
                ctl_stage = 0;
                if (addr_pend == 1) begin
                  dev_addr = pend_addr; addr_pend = 0;
                  $strobe("[uac] %e s: address set to %d", $abstime, dev_addr);
                end
              end
              last_kind = 0;
            end
          end
        end
        rx_state = 3; wcnt = 0;                              // wait for end of EOP
      end else if (st == 3) begin
        rx_state = 0;                                        // SE1: illegal, give up
      end else begin
        bv = (st == samp_prev) ? 1 : 0;                      // NRZI: no change = 1
        samp_prev = st;
        if (rx_state == 1) begin
          if (bv == 1) begin                                 // end of SYNC
            rx_state = 2; ones = 1; bitpos = 0; curbyte = 0; nb = 0;
          end
        end else begin
          if (ones == 6) begin
            ones = 0;                                        // stuffed bit: discard
          end else begin
            if (bv == 1) ones = ones + 1; else ones = 0;
            curbyte = curbyte | (bv << bitpos);
            bitpos = bitpos + 1;
            if (bitpos == 8) begin
              if (nb < 200) rxbuf[nb] = curbyte;
              nb = nb + 1; bitpos = 0; curbyte = 0;
            end
          end
        end
      end
    end

  end else begin                                             // rx_state 3: EOP ends, J returns
    if (st == 1) begin
      wcnt = wcnt + 1;
      if (tx_req == 1) begin
        if (wcnt >= 16) begin                                // ~2 bit times turn-around
          // ---- build symbol stream: SYNC | PID | data | CRC16 | EOP ----
          txs[0] = 2; txs[1] = 1; txs[2] = 2; txs[3] = 1;
          txs[4] = 2; txs[5] = 1; txs[6] = 2; txs[7] = 2;    // KJKJKJKK
          k = 8; cur = 2; ones = 1;
          if (tx_pid == 3 || tx_pid == 11) begin
            c = 65535;
            for (i = 0; i < tx_nd; i = i + 1) c = crc16_byte(c, txd[i]);
            c = c ^ 65535;
            crcl = c & 255; crch = (c >> 8) & 255;
            n = 1 + tx_nd + 2;
          end else begin
            crcl = 0; crch = 0;
            n = 1;
          end
          for (bi = 0; bi < n; bi = bi + 1) begin
            if (bi == 0)              bb = tx_pid | ((15 - tx_pid) << 4);
            else if (bi <= tx_nd)     bb = txd[bi - 1];
            else if (bi == tx_nd + 1) bb = crcl;
            else                      bb = crch;
            for (j = 0; j < 8; j = j + 1) begin
              if (((bb >> j) & 1) == 1) begin
                txs[k] = cur; k = k + 1; ones = ones + 1;
                if (ones == 6) begin                         // bit stuffing
                  cur = (cur == 1) ? 2 : 1; txs[k] = cur; k = k + 1; ones = 0;
                end
              end else begin
                cur = (cur == 1) ? 2 : 1; txs[k] = cur; k = k + 1; ones = 0;
              end
            end
          end
          txs[k] = 0; txs[k + 1] = 0; txs[k + 2] = 1;        // EOP: SE0 SE0 J
          tx_cnt = k + 3;
          tx_on = 1; tx_idx = 0; tx_tick = 0; drv_en = 1; tx_req = 0;
          rx_state = 0;
        end
      end else begin
        rx_state = 0;
      end
    end else begin
      wcnt = 0;
    end
  end
end

// ---------------------------------------------------------- transmitter
if (tx_on == 1) begin
  if (tx_tick == 0) begin
    if (tx_idx < tx_cnt) begin
      s = txs[tx_idx]; tx_idx = tx_idx + 1;
      if (s == 1)      begin vdp_t = vcc; vdm_t = 0.0; end   // J
      else if (s == 2) begin vdp_t = 0.0; vdm_t = vcc; end   // K
      else             begin vdp_t = 0.0; vdm_t = 0.0; end   // SE0
    end else begin
      drv_en = 0; tx_on = 0; vdp_t = vcc; vdm_t = 0.0;       // release the bus
      rx_state = 0; cnt = 0; samp_prev = 1; se0_cnt = 0;
    end
  end
  tx_tick = (tx_tick + 1) % 8;
end

prev_st = st;
"""

INIT_STATE = r"""
attached = 0; drv_en = 0; prev_st = 0; samp_prev = 1; cnt = 0; rx_state = 0;
ones = 0; bitpos = 0; curbyte = 0; nb = 0; se0_cnt = 0; wcnt = 0;
tx_req = 0; tx_on = 0; tx_idx = 0; tx_cnt = 0; tx_tick = 0; tx_pid = 0; tx_nd = 0;
expect_k = 0; expect_ep = 0; dev_addr = 0; pend_addr = 0; addr_pend = 0; configured = 0; cfg_val = 0;
ctl_stage = 0; in_src = 0; in_len = 0; in_off = 0; in_tog = 1; in_base = 0; req_wl = 0;
last_kind = 0; last_len = 0; set_kind = 0; crc_ok = 0; f = 0;
alt1 = 0; alt2 = 0; mute = 0; freq_in = 48000; freq_out = 48000;
iso_in_cnt = 0; iso_out_cnt = 0; iso_out_bytes = 0; iso_crc_err = 0; iso_seq = 0;
lb_valid = 0; lb_len = 0;
for (i = 0; i < 8; i = i + 1) ctlb[i] = 0;
vdp_t = vcc; vdm_t = 0.0;                       // J state when driven
"""

DECLS = f"""  // ---------------------------------------------------------------- data tables
  integer dev_desc [0:17];
  integer cfg_desc [0:{len(cfg) - 1}];
  integer str_desc [0:{len(strs) - 1}];

  // ---------------------------------------------------------------- engine state
  integer rxbuf [0:199];
  integer txd   [0:191];
  integer txs   [0:2047];
  integer lbuf  [0:191];                        // last isochronous OUT payload (loopback)
  integer ctlb  [0:7];                          // short control-read data

  integer attached, drv_en;
  integer dpv, dmv, st, prev_st, samp_prev, cnt, rx_state, ones, bitpos, curbyte, nb, bv;
  integer se0_cnt, wcnt;
  integer tx_req, tx_pid, tx_nd, tx_on, tx_idx, tx_cnt, tx_tick;
  integer i, j, k, s, n, t, c, f, cur, bi, bb, crcl, crch, pid, chk, a, e, crc_ok;
  integer bm, br, wv, wi, wl;
  integer expect_k, expect_ep, dev_addr, pend_addr, addr_pend, configured, cfg_val;
  integer ctl_stage, in_src, in_len, in_off, in_tog, in_base, req_wl, last_kind, last_len, set_kind;
  integer alt1, alt2, mute, freq_in, freq_out;
  integer iso_in_cnt, iso_out_cnt, iso_out_bytes, iso_crc_err, iso_seq, lb_valid, lb_len;

  real vdp_t, vdm_t, vdp, vdm;
"""

FEATURES = """//   * 1.5 kOhm pull-up on D+ (full-speed signature), connected after t_attach
//   * analog driver (rdrv, edge time trf) and threshold receiver (vth)
//   * 8x oversampling receiver with transition re-sync, NRZI decode, bit
//     un-stuffing, EOP and bus-reset (SE0 > 2.5 us) detection; CRC16 of every
//     host DATA packet checked
//   * transmitter: SYNC, PID, data (up to 192 B), CRC16, bit stuffing, EOP
//   * endpoint 0 (control, 64-byte packets): GET_DESCRIPTOR (device 18 B,
//     configuration 184 B in three packets, strings 0 / 1 / 2; device
//     qualifier and others STALL), GET_STATUS, SET_ADDRESS (applied after the
//     status stage), SET / GET_CONFIGURATION, SET / GET_INTERFACE (IF1 / IF2
//     alternate setting 0 / 1), CLEAR / SET_FEATURE (accepted), and the USB
//     Audio Class 1.0 requests SET_CUR / GET_CUR of the endpoint sampling
//     frequency (48 kHz only: another rate STALLs the status stage) and of the
//     feature-unit-2 master mute; others STALL
//   * USB Audio Class 1.0 function, 2 in / 2 out, 16 bit, 48 kHz:
//       IF0 AudioControl: IT1 microphone -> FU2 mute -> OT3 USB streaming,
//                         IT4 USB streaming -> OT5 headphones
//       IF1 AudioStreaming capture,  alt 1: EP1 IN  isochronous (async), 192 B
//       IF2 AudioStreaming playback, alt 1: EP1 OUT isochronous (adaptive), 192 B
//   * isochronous OUT (EP1, IF2 alt 1): no handshake; a packet with a good
//     CRC16 is stored (loopback buffer), a bad one is dropped and counted
//   * isochronous IN (EP1, IF1 alt 1): DATA0, no handshake; the last OUT
//     packet if one arrived since the previous IN (loopback, as a cable from
//     line out to line in), otherwise 192 bytes of the pattern (n + seq) & FFh,
//     seq counting the IN packets; no response while IF1 is in alt 0
//   * SOF packets are ignored (no suspend modelling, no frame timing)
//
// Level convention (full speed):  J = D+ high / D- low,  K = D+ low / D- high
//
// Simplifications: DATA toggles of the host are not checked; token CRC5 is not
// checked; no HID interface, volume control or feedback endpoint; the audio
// payload is a test pattern / loopback (no clock recovery, no codec)."""

GEN_NOTE = ("// GENERATED by gen_uac_models.py from one protocol engine together with\n"
            "// {other}: edit the generator, not this file.")

def indent(text, n):
    pad = " " * n
    return "\n".join((pad + l) if l.strip() else "" for l in text.strip("\n").split("\n"))

def offs(text):
    return text.replace("s1_off", str(s1_off)).replace("s2_off", str(s2_off))

def write_va():
    body = f"""// =============================================================================
// usb_fs_uac.va
//
// Verilog-A model of a USB FULL-SPEED audio interface (USB Audio Class 1.0,
// 12 Mbit/s) on the DP / DM lines, for the USB audio system test
// (AFE/ams/tb_ams_uac.vams; Icarus port fs_uac_bm.v, tb_ams_uac_shadow.v).
// Descriptor layout after the draft in old/ (an entry-level 2 x 2 interface).
//
{FEATURES}
//
{GEN_NOTE.format(other="fs_uac_bm.v (Icarus)")}
// =============================================================================
`include "constants.vams"
`include "disciplines.vams"

module usb_fs_uac (dp, dm);
  inout dp, dm;
  electrical dp, dm;

  parameter real    vcc        = 3.3;
  parameter real    rpu        = 1500.0;        // D+ pull-up
  parameter real    rdrv       = 36.0;          // driver output resistance
  parameter real    rin        = 1.0e6;         // receiver input resistance
  parameter real    cpin       = 10.0e-12;      // pin capacitance
  parameter real    vth        = 1.65;          // logic threshold
  parameter real    tbit       = 83.3333e-9;    // full-speed bit time
  parameter real    trf        = 8.0e-9;        // driver rise/fall time (4..20 ns)
  parameter real    t_attach   = 20.0e-6;       // plug-in time
  parameter integer rst_ticks  = 240;           // SE0 ticks (tbit/8 each) = bus reset (~2.5 us)

  parameter real tick = tbit / 8.0;

{DECLS}
  // CRC16 (x^16+x^15+x^2+1), reflected, one byte
  analog function integer crc16_byte;
    input crc, b;
    integer crc, b;
    integer ii, cc, x;
    begin
      cc = crc;
      for (ii = 0; ii < 8; ii = ii + 1) begin
        x  = (cc ^ (b >> ii)) & 1;
        cc = cc >> 1;
        if (x == 1) cc = cc ^ 40961;          // 0xA001
      end
      crc16_byte = cc;
    end
  endfunction

  analog begin

    // ------------------------------------------------------------ initialisation
    @(initial_step) begin
{indent(chr(10).join(INIT_TABLES), 6)}
{indent(INIT_STATE, 6)}
    end

    // ------------------------------------------------------------ attach
    @(timer(t_attach)) begin
      attached = 1;
      $strobe("[uac] %e s: attached (D+ pull-up connected)", $abstime);
    end

    // ------------------------------------------------------------ 8x oversampled engine
    @(timer(0.0, tick)) begin
{indent(offs(ENGINE), 6)}
    end

    // ------------------------------------------------------------ analog front end
    vdp = transition(vdp_t, 0.0, trf, trf);
    vdm = transition(vdm_t, 0.0, trf, trf);

    if (drv_en == 1) begin
      I(dp) <+ (V(dp) - vdp) / rdrv;
      I(dm) <+ (V(dm) - vdm) / rdrv;
    end else begin
      I(dp) <+ V(dp) / rin;
      I(dm) <+ V(dm) / rin;
    end
    if (attached == 1) I(dp) <+ (V(dp) - vcc) / rpu;               // 1.5k pull-up on D+
    I(dp) <+ ddt(cpin * V(dp));
    I(dm) <+ ddt(cpin * V(dm));
  end
endmodule
"""
    open(os.path.join(HERE, "usb_fs_uac.va"), "w").write(body)

def to_icarus(text):
    t = text.replace("$strobe(", "$display(").replace("$abstime", "abstime(0)")
    t = t.replace("V(dp)", "$bitstoreal(dp_v)").replace("V(dm)", "$bitstoreal(dm_v)")
    t = t.replace("%d", "%0d")
    return t

def write_bm():
    body = f"""//-----------------------------------------------------------------------------
// fs_uac_bm.v - event-driven (Icarus) port of the Verilog-A full-speed USB
//               audio interface usb_fs_uac.va (same directory), testbench only
//
// Same behaviour as usb_fs_uac.va: the same variables, descriptors and
// protocol engine, evaluated on the same timer (every tick = tbit / 8, first
// at t = 0) and printing the same "[uac]" messages.  Only the analog front end
// is mapped to the electrical convention of the afe_*_bm models (afe_line_bm.v:
// per wire a Norton pair *_g [S] / *_i [A] as $realtobits; the line voltages
// come back on dp_v / dm_v), as in fs_msc_bm.v:
//   * driver on (drv_en): voltage source vdp / vdm behind rdrv; the source
//     ramps linearly to its target in trf (transition(), stepped in 25 steps)
//   * driver off: rin to ground
//   * after t_attach: rpu from DP to vcc (full-speed signature)
//   * cpin is not modelled (afe_line_bm has no capacitance)
//
{FEATURES}
//
{GEN_NOTE.format(other="usb_fs_uac.va (Verilog-A)")}
//-----------------------------------------------------------------------------
`timescale 1ns/1ps

module fs_uac_bm #(
    parameter real    vcc        = 3.3,
    parameter real    rpu        = 1500.0,        // D+ pull-up
    parameter real    rdrv       = 36.0,          // driver output resistance
    parameter real    rin        = 1.0e6,         // receiver input resistance
    parameter real    vth        = 1.65,          // logic threshold
    parameter real    tbit       = 83.3333e-9,    // full-speed bit time
    parameter real    trf        = 8.0e-9,        // driver rise/fall time (4..20 ns)
    parameter real    t_attach   = 20.0e-6,       // plug-in time
    parameter integer rst_ticks  = 240            // SE0 ticks (tbit/8 each) = bus reset (~2.5 us)
) (
    input  wire [63:0] dp_v, dm_v,                // line voltages (afe_line_bm)
    output reg  [63:0] dp_g, dp_i,                // Norton contribution to DP
    output reg  [63:0] dm_g, dm_i                 // and to DM
);
  localparam real tick    = tbit / 8.0;
  localparam real tick_ns = tick * 1.0e9;

{DECLS}
  // $abstime of the Verilog-A model, in seconds
  function real abstime(input dummy);
    abstime = $realtime * 1.0e-9;
  endfunction

  // CRC16 (x^16+x^15+x^2+1), reflected, one byte
  function integer crc16_byte(input integer crc, input integer b);
    integer ii, cc, x;
    begin
      cc = crc;
      for (ii = 0; ii < 8; ii = ii + 1) begin
        x  = (cc ^ (b >> ii)) & 1;
        cc = cc >> 1;
        if (x == 1) cc = cc ^ 40961;          // 0xA001
      end
      crc16_byte = cc;
    end
  endfunction

  // ------------------------------------------------------------ initialisation
  initial begin
{indent(chr(10).join(INIT_TABLES), 4)}
{indent(INIT_STATE, 4)}
    vdp = vdp_t; vdm = vdm_t;
  end

  // ------------------------------------------------------------ attach
  initial begin
    #(t_attach * 1.0e9);
    attached = 1;
    $display("[uac] %e s: attached (D+ pull-up connected)", abstime(0));
  end

  // ------------------------------------------------------------ 8x oversampled engine
  initial begin
    #0;
    forever begin
      engine_tick;
      #(tick_ns);
    end
  end

  task engine_tick;
    begin
{indent(to_icarus(offs(ENGINE)), 6)}
    end
  endtask

  // ------------------------------------------------------------ analog front end
  // transition(v_t, 0, trf, trf): linear ramp of the source to its target in
  // trf, stepped in 25 steps (as afe_fsls_bm); a new target restarts the ramp
  // from the present value
  always begin
    if ((vdp != vdp_t) || (vdm != vdm_t)) begin
      #(trf * 1.0e9 / 25.0);
      vdp = ramp(vdp, vdp_t, vcc / 25.0);
      vdm = ramp(vdm, vdm_t, vcc / 25.0);
    end else
      @(vdp_t or vdm_t);
  end

  function real ramp(input real v, input real tgt, input real dv);
    begin
      if (v < tgt) ramp = (tgt - v <= dv) ? tgt : v + dv;
      else         ramp = (v - tgt <= dv) ? tgt : v - dv;
    end
  endfunction

  // I(dp) <+ (V(dp) - vdp) / rdrv  or  V(dp) / rin;  I(dm) likewise, plus the
  // pull-up (V(dp) - vcc) / rpu once attached.  Norton form for afe_line_bm:
  // g = 1 / R, i = Vsource / R.
  real gp, ip, gm, im;
  always @(drv_en or attached or vdp or vdm) begin
    if (drv_en == 1) begin
      gp = 1.0 / rdrv; ip = vdp / rdrv;
      gm = 1.0 / rdrv; im = vdm / rdrv;
    end else begin
      gp = 1.0 / rin;  ip = 0.0;
      gm = 1.0 / rin;  im = 0.0;
    end
    if (attached == 1) begin gp = gp + 1.0 / rpu; ip = ip + vcc / rpu; end
    dp_g = $realtobits(gp); dp_i = $realtobits(ip);
    dm_g = $realtobits(gm); dm_i = $realtobits(im);
  end
endmodule
"""
    open(os.path.join(HERE, "fs_uac_bm.v"), "w").write(body)

if __name__ == "__main__":
    write_va()
    write_bm()
    print(f"usb_fs_uac.va, fs_uac_bm.v written (configuration {len(cfg)} B, strings {len(strs)} B)")

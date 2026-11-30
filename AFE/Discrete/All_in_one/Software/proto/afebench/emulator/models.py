"""afebench.emulator.models - behaviour of the four blocks on virtual time

Plausible, simple models with the numbers of the board docs, so sweeps,
calibrations and statistics have something realistic to find:

  TX   packet sequencer (Test_Packet / user / J / K / chirp / PRBS7, HS / FS / LS
       timing, repeat with gap), amplitude DAC, line-state receivers
  RX   squelch / disconnect counters from the line amplitude and the per-board
       trip ratios, capture arm / trigger / done, synthetic capture buffer
  PLL  VCO f(VTUNE), closed-loop lock with T_LOCK / T_DLD, the REFSEL table,
       26 MHz without REAL26 not locking, FCNT, VTUNE ADC, PHASE, LOL
  CDR  free-running replica VCO (coarse + V_A + board offset), lock to the
       FPGA pattern or the RX loop, packet / PRBS counters, BER bathtub over IDLY

Board-specific constants (the "unknown" real values a calibration finds) are in
BoardParams (afebench.emulator.board).
"""
import math

F_HS, F_FS, F_LS = 480e6, 12e6, 1.5e6
TICK = 1.0 / 60e6


class Model:
    def __init__(self, board, name):
        self.board = board
        self.name = name
        self.t = 0.0
        self.regs = None                    # set by the board (RegFile)

    def advance(self, t):
        if t > self.t:
            self._step(self.t, t)
            self.t = t

    def _step(self, t0, t1):
        pass

    def ro_value(self, reg, t):
        return 0

    def on_write(self, reg, old, new, k, byte, t):
        pass

    def on_wo(self, reg, byte, t):
        pass

    def on_pulse(self, field, t):
        pass

    def dump_word(self, index):
        return 0


# ====================================================================== TX
class TxModel(Model):
    SYNC_BYTES = {0: 4, 1: 1, 2: 1, 3: 1}
    RATE = {0: F_HS, 1: F_FS, 2: F_LS, 3: F_FS}

    def __init__(self, board):
        super().__init__(board, "TX")
        self.running = False
        self.t_start = 0.0
        self.single = False
        self.pkts_done = 0                  # packets finished before the current run
        self.buf = bytearray(64)
        self.dac_code = 1200
        self.hs_bursts = 0                  # HS packets put on the line (CDR data)
        self.bursts = 0                     # packets / patterns of any speed (squelch, disconnect, edges)
        self.t_stop = -1.0                  # end of the last run (single shots: the RX sees them at the end)

    # --- configuration ---
    def speed(self):
        return self.regs.f("CTRL", "SPEED")

    def body_bytes(self):
        pat = self.regs.f("PATTERN", "PATTERN")
        if pat == 0:
            return 56                        # Test_Packet body
        n = self.regs.get("LEN")
        if pat == 5:
            return n + 3                     # DATA0, LEN PRBS7 bytes, CRC16
        return max(1, min(64, n)) if pat == 1 else max(1, n)

    def packet_time(self):
        """line time of one packet: the stuffed line bits of usb.line_bits (cached)"""
        sp = self.speed()
        pat = self.regs.f("PATTERN", "PATTERN")
        sync = not self.regs.f("CTRL", "SYNC_DIS")
        n = self.regs.get("LEN")
        key = (sp, pat, sync, n, bytes(self.buf) if pat == 1 else b"")
        if key != getattr(self, "_pt_key", None):
            from .. import usb
            pkt = usb.tx_packet(pat, n, bytes(self.buf))
            nbits = len(usb.line_bits(pkt, hs=sp == 0, sync=sync)) if pkt is not None else max(1, n) * 8
            self._pt_key, self._pt = key, nbits / self.RATE[sp]
        return self._pt

    def cycle_time(self):
        return self.packet_time() + (self.regs.get("GAP") + 4) * TICK       # + tx_seq pipeline ticks

    def update_dac(self):
        ovr = self.regs.get("DAC")
        if ovr & 0x8000:
            self.dac_code = ovr & 0xFFF
        else:
            amp = self.regs.f("TRIM_TX", "TX_AMP")
            self.dac_code = max(0, min(4095, 1200 + (amp - 8) * 30))

    # --- run state ---
    def packets_total(self, t):
        """packets finished up to time t (monotonic)"""
        if not self.running:
            return self.pkts_done
        n = int((t - self.t_start) // self.cycle_time()) + (1 if (t - self.t_start) % self.cycle_time() >= self.packet_time() else 0)
        if self.single:
            n = min(n, 1)
        return self.pkts_done + n

    def _stop(self, t):
        self.pkts_done = self.packets_total(t)
        self.running = False
        self.t_stop = t

    def _step(self, t0, t1):
        n0 = self.packets_total(t0)
        on_line = self.drives_line(t0) and self.speed() == 0 and self.regs.f("PATTERN", "PATTERN") != 4
        on_any = self.drives_line(t0)
        if self.running and self.single and t1 >= self.t_start + self.packet_time():
            self.pkts_done += 1                     # exactly one (no float rounding at the end)
            self.running = False
            self.t_stop = self.t_start + self.packet_time()
        n = self.packets_total(t1) - n0
        if on_line:
            self.hs_bursts += n
        if on_any:
            self.bursts += n

    def drives_line(self, t):
        return self.running and not self.regs.f("CTRL", "DRV_DIS")

    def hs_current_ma(self):
        return 17.78 * self.dac_code / 1200.0

    def on_write(self, reg, old, new, k, byte, t):
        if reg.name == "CTRL":
            go0, go1 = old & 1, new & 1
            if go1 and not go0:
                if self.running:
                    self._stop(t)
                self.running, self.t_start = True, t
                self.single = not (new & 2)
                if not (new >> 5) & 1:                  # DRV_DIS = 0: it will drive the line
                    self.board.line.note_start(self.board, t)
            elif not go1 and go0 and self.running and not self.single:
                self._stop(t)
        elif reg.name in ("TRIM_TX", "DAC"):
            self.update_dac()

    def on_wo(self, reg, byte, t):
        if reg.name == "BUF_DATA":
            a = self.regs.get("BUF_ADDR")
            self.buf[a] = byte
            self.regs.store["BUF_ADDR"] = (a + 1) & 0x3F

    def ro_value(self, reg, t):
        if reg == "STATUS":
            line = self.board.line
            rx_on = self.regs.f("TERM", "FS_RX_EN")
            dp, dm = line.fs_levels() if rx_on else (0, 0)
            busy = self.running
            return (busy | (self.drives_line(t) << 1) | (1 << 2) | ((dp and not dm) << 3)
                    | (dp << 4) | (dm << 5) | (self.board.vbus << 6))
        if reg == "PKT_CNT":
            return self.packets_total(t) & 0xFF
        return 0


# ====================================================================== RX
class RxModel(Model):
    def __init__(self, board):
        super().__init__(board, "RX")
        self.sq_cnt = 0
        self.dc_cnt = 0
        self.armed = False
        self.done = False
        self.trig_addr = 0
        self.capture_id = 0
        self.last_bursts = 0
        self.trig_src = 0
        self.cap = None                     # capture words, built at the trigger

    def sq_trip_mv(self):
        return self.board.p.sq_ratio * self.regs.get("DAC_SQ")

    def dc_trip_mv(self):
        return self.board.p.dc_ratio * self.regs.get("DAC_DC")

    def _step(self, t0, t1):
        line = self.board.line
        bursts = line.bursts(t1)
        n = bursts - self.last_bursts
        self.last_bursts = bursts
        if not self.regs.f("CTRL", "RX_EN"):
            return
        self.talker = line.recent_talker(t1, window=max(0.005, t1 - t0)) if n > 0 else line.recent_talker(t1)
        amp = line.amplitude_mv(self.board, self.talker) if n > 0 and self.talker is not None else 0.0
        sq = n if (n > 0 and amp > self.sq_trip_mv()) else 0
        dc = n if (n > 0 and amp > self.dc_trip_mv()) else 0
        self.sq_cnt = (self.sq_cnt + sq) & 0xFFFF
        self.dc_cnt = (self.dc_cnt + dc) & 0xFFFF
        if self.armed and not self.done:
            src = self.regs.f("TRIG", "SRC")
            if (src == 1 and sq) or (src == 2 and dc) or (src == 3 and n > 0):
                self._trigger()

    def _trigger(self):
        """the buffer is frozen at the trigger: the capture words are built from the line now"""
        from .capture import build
        self.armed, self.done = False, True
        self.capture_id += 1
        self.trig_addr = (self.capture_id * 2731 + 517) & 0x1FFF
        self.trig_src = self.regs.f("TRIG", "SRC")
        self.cap = build(self.board, self.regs, self.trig_src, 1 << 13, seed=self.capture_id,
                         talker=getattr(self, "talker", None))

    def on_pulse(self, field, t):
        if field.name == "ARM":
            self.armed, self.done = True, False
            if self.regs.f("TRIG", "SRC") == 0:
                self.talker = self.board.line.recent_talker(t)
                self._trigger()

    def ro_value(self, reg, t):
        if reg == "STATUS":
            line = self.board.line
            en = self.regs.f("CTRL", "RX_EN")
            amp = line.amplitude_mv(self.board) if line.active(t) else 0.0
            active = en and amp > self.sq_trip_mv()
            disc = en and amp > self.dc_trip_mv()
            return (1 | (1 << 1) | (self.armed << 2) | (self.done << 3) | (self.board.vbus << 4)
                    | ((0 if active else 1) << 5) | ((1 if disc else 0) << 6))
        if reg == "TRIG_ADDR":
            return self.trig_addr
        if reg == "SQ_CNT":
            return self.sq_cnt
        if reg == "DC_CNT":
            return self.dc_cnt
        return 0

    def dump_word(self, index):
        """word `index` of the dump (0 = trigger word - PRE): the line as sampled at the trigger"""
        if self.cap is None:
            return 0                                # never triggered
        return self.cap[index & 0x1FFF]


# ====================================================================== PLL
class PllModel(Model):
    TABLE = {0: (2, 25, 4), 1: (1, 10, 1), 2: (1, 10, 1), 3: (1, 10, 1)}

    def __init__(self, board):
        super().__init__(board, "PLL")
        self.t_en = 0.0
        self.lock_seen = None
        self.dld_seen = None
        self.lol = False
        self.prog = (1, 10, 1)              # R, N, CPI programmed in the ADF4002
        self.open_prog = False
        self.restarts = 1                   # PLL_EN = 1 from reset counts as the first start
        self.was_locked = False

    def f_ref(self):
        src = self.regs.f("CTRL", "REFSRC")
        return {0: 24e6, 1: 19.2e6}.get(src, self.board.p.ext_ref_hz)

    def vco_hz(self, v):
        p = self.board.p
        return F_HS + p.pll_kvco * (v - p.pll_v480)

    def target_v(self):
        r, n, _ = self.prog
        f = self.f_ref() / r * 2 * n
        p = self.board.p
        return p.pll_v480 + (f - F_HS) / p.pll_kvco, f

    def enabled(self):
        return bool(self.regs.f("CTRL", "PLL_EN"))

    def state(self, t):
        """(vtune V, f_vco Hz, locked)"""
        if not self.enabled():
            return 0.0, 0.0, False
        if self.open_prog:
            v = self.regs.get("DAC") / 1000.0
            v = min(max(v, 0.0), 4.5)
            return v, self.vco_hz(v), False
        v, f = self.target_v()
        if 0.3 <= v <= 4.4:
            locked = (t - self.t_en) >= self.board.p.pll_t_lock
            return v, f, locked
        v = 4.5 if v > 4.4 else 0.3
        return v, self.vco_hz(v), False

    def _step(self, t0, t1):
        _, _, locked = self.state(t1)
        if self.enabled() and locked and self.lock_seen is None:
            self.lock_seen = self.t_en + self.board.p.pll_t_lock
            self.dld_seen = self.t_en + self.board.p.pll_t_dld
        if self.was_locked and not locked:
            self.lol = True
        self.was_locked = locked

    def program(self):
        self.prog = (self.regs.get("R_DIV"), self.regs.get("N_DIV"), self.regs.get("CPI"))
        self.open_prog = bool(self.regs.f("CTRL", "OPEN_LOOP"))
        self.regs.event("adf_le")

    def on_write(self, reg, old, new, k, byte, t):
        if reg.name == "CTRL":
            if (new & 1) and not (old & 1):
                self.t_en, self.lock_seen, self.dld_seen = t, None, None
                self.restarts += 1
            if (new ^ old) & 2:
                self.program()
        elif reg.name == "REFSEL":
            rs, r26 = new & 3, (new >> 7) & 1
            r, n, cpi = (13, 120, 7) if (rs == 2 and r26) else self.TABLE[rs]
            for name, v in (("R_DIV", r), ("N_DIV", n), ("CPI", cpi)):
                self.regs.store[name] = v
            self.program()

    def on_wo(self, reg, byte, t):
        if reg.name == "PROG":
            self.program()

    def on_pulse(self, field, t):
        if field.name == "LOL_CLR":
            self.lol = False

    def cdr_ch_out_v(self, t):
        """CDR_CH_OUT_PLL: the VTUNE replica for the CDR's coarse input"""
        v, _, _ = self.state(t)
        return v * self.board.p.pll_replica_gain

    def ro_value(self, reg, t):
        v, f, locked = self.state(t)
        rs = self.regs.f("REFSEL", "REFSEL")
        if reg == "STATUS":
            muxsel = self.regs.f("MUXSEL", "MUXSEL")
            mux = locked if muxsel == 1 else (int(t * 1e6) & 1)
            refsel_err = self.enabled() and not self.open_prog and not locked and (t - self.t_en) > 2 * self.board.p.pll_t_lock
            alive = self.enabled() and f > 0
            return (1 | (locked << 1) | (self.lol << 2) | (refsel_err << 3) | (mux << 4)
                    | ((locked and self.restarts > 0) << 6) | (alive << 7))
        if reg == "ADC":
            return max(0, min(4095, int(round(v * 4096 / 5.02))))
        if reg == "FCNT":
            if f <= 0:
                return 0
            return int(round(f / 8 * 16384 / self.f_ref())) & 0xFFFFFF
        if reg == "T_LOCK":
            return 0xFFFF if self.lock_seen is None else int(round((self.lock_seen - self.t_en) * 1e6))
        if reg == "T_DLD":
            return 0xFFFF if self.dld_seen is None else int(round((self.dld_seen - self.t_en) * 1e6))
        if reg == "PHASE":
            ok = locked and self.restarts > 0
            return (ok << 7) | ((self.restarts * 5 + 3) % 8 if ok else 0)
        if reg == "PH_ERR":
            return 0
        if reg == "FB_DIV":
            return 25 if rs == 0 else 20
        return 0


# ====================================================================== CDR
class CdrModel(Model):
    def __init__(self, board):
        super().__init__(board, "CDR")
        self.txpkt = self.rxpkt = self.rxok = 0
        self.losts = 0
        self.lostmax, self.lostmin = 0, 255
        self.pbits = self.perr = 0.0
        self.t_run = 0.0                    # start of the current TX run
        self.pk_base = 0
        self.last_line_bursts = 0

    def alive(self):
        return self.regs.f("CTRL", "CDR_EN") and not self.regs.f("CTRL", "VCO_OFF")

    def coarse_v(self, t):
        cs = self.regs.f("CTRL", "CSRC")
        if cs == 2:
            return self.regs.get("DACB") / 1000.0
        if cs == 1:
            return self.board.blocks["PLL"].model.cdr_ch_out_v(t) if "PLL" in self.board.blocks else 0.0
        return self.board.p.cdr_open_coarse_v      # switch open: the input's bias network

    def free_hz(self, t):
        p = self.board.p
        f = F_HS * (1 + p.cdr_offset_ppm * 1e-6)
        f += p.cdr_kc * (self.coarse_v(t) - 3.12)
        f += p.cdr_kva * (self.regs.get("DACA") / 1000.0 - 2.6)
        return f

    def data_source(self):
        if self.regs.f("CTRL", "DSRC_FPGA"):
            return "fpga" if self.regs.get("TXMODE") else None
        if self.regs.f("CTRL", "DSRC_RX"):
            return "rx"
        return None                         # SMA: nothing connected in the emulator

    def ppm(self, t):
        return (self.free_hz(t) / F_HS - 1) * 1e6

    def data_ppm(self, t):
        """rate of the incoming data: the own FPGA pattern, or the talker on the line"""
        if self.data_source() == "rx":
            tk = self.board.line.talkers(t)
            if tk:
                return tk[0].p.clk_ppm
        return self.board.p.clk_ppm

    def locked(self, t):
        if not self.alive() or self.regs.f("CTRL", "FF_SET"):
            return False
        src = self.data_source()
        if src is None:
            return False
        if src == "rx" and not self.board.line.hs_active(t):
            return False
        return abs(self.ppm(t) - self.data_ppm(t)) < self.board.p.cdr_pull_ppm

    def lost_bits(self, t):
        return min(31, 3 + int(abs(self.ppm(t) - self.data_ppm(t)) / 400))

    def pkt_time(self):
        return (self.regs.get("TXLEN") + 1 + 4 + 2) * 8 / F_HS + 4 * (self.regs.get("TXGAP") + 1) * TICK

    def ber(self):
        tap = self.regs.get("IDLY")
        d = abs(tap - self.board.p.cdr_eye_center)
        if d <= self.board.p.cdr_eye_half:
            return 0.0
        return min(0.5, 10 ** (-12 + 3 * (d - self.board.p.cdr_eye_half)))

    def _step(self, t0, t1):
        dt = t1 - t0
        mode = self.regs.get("TXMODE")
        lk = self.locked(t1)
        src = self.data_source()
        if mode == 1:
            n_new = int((t1 - self.t_run) / self.pkt_time()) - self.pk_base
            if n_new > 0:
                self.pk_base += n_new
                self.txpkt += n_new
                if lk and src == "fpga":
                    self._rx(n_new, ok=True, t=t1)
        if src == "rx":
            b = self.board.line.hs_bursts(t1)
            n = b - self.last_line_bursts
            self.last_line_bursts = b
            if n > 0 and lk:
                self._rx(n, ok=False, t=t1)        # the checker expects its own payload
        if mode == 2 and lk and src == "fpga":
            words = dt * 60e6
            self.pbits += words
            self.perr += words * 8 * self.ber() * 3
        self.txpkt &= 0xFFFFFF

    def _rx(self, n, ok, t):
        lb = self.lost_bits(t)
        self.rxpkt = (self.rxpkt + n) & 0xFFFFFF
        if ok:
            self.rxok = (self.rxok + n) & 0xFFFFFF
        self.losts = (self.losts + n * lb) & 0xFFFFFF
        self.lostmax = max(self.lostmax, min(31, lb + 1))
        self.lostmin = min(self.lostmin, max(0, lb - 1))

    def on_write(self, reg, old, new, k, byte, t):
        if reg.name == "TXMODE" and new != old:
            self.t_run, self.pk_base = t, 0
        if reg.name == "CTRL" and ((new ^ old) & 0x40):
            self.last_line_bursts = self.board.line.hs_bursts(t)

    def on_pulse(self, field, t):
        if field.name == "CLR":
            self.txpkt = self.rxpkt = self.rxok = self.losts = 0
            self.lostmax, self.lostmin = 0, 255
            self.pbits = self.perr = 0.0

    def ro_value(self, reg, t):
        lk = self.locked(t)
        if reg == "STATUS":
            alive = self.alive()
            sync = lk and self.regs.get("TXMODE") == 2 and self.ber() < 1e-3
            busy = self.regs.get("TXMODE") != 0
            return 1 | (alive << 1) | (1 << 2) | (sync << 3) | (busy << 4) | (alive << 5)
        if reg == "ADC":
            v = 2.5 + max(-2.4, min(2.4, -self.ppm(t) / 1000.0)) if lk else 2.5
            return int(round(v * 4096 / 5.02))
        if reg == "FCNT":
            if not self.alive():
                return 0
            f = self.free_hz(t)
            if lk:                                  # pulled towards the data rate
                mode = self.regs.get("TXMODE")
                busy = 1.0 if mode in (2, 3) or self.data_source() == "rx" else 0.5
                fd = F_HS * (1 + self.data_ppm(t) * 1e-6)
                f = fd + (f - fd) * (1 - busy)
            f /= 1 + self.board.p.clk_ppm * 1e-6    # counted against this board's 60 MHz
            return int(round(f / 8 * (1 << 20) / 60e6)) & 0xFFFFFF
        return {"TXPKT": self.txpkt, "RXPKT": self.rxpkt, "RXOK": self.rxok, "LOSTS": self.losts,
                "LOSTMAX": self.lostmax, "LOSTMIN": self.lostmin if self.rxpkt else 0,
                "PBITS": int(self.pbits) & 0xFFFFFFFF, "PERR": int(self.perr) & 0xFFFFFFFF}.get(reg, 0)

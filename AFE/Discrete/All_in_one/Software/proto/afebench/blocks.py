"""afebench.blocks - typed drivers of the four blocks (SOFTWARE_PLAN.md 4.3)

    link = Link(transport)
    drv = driver_for(link)                 # driver of the block the switches select
    cdr = CdrDriver(link); cdr.set(CTRL={"CDR_EN": 1}); cdr.freq_hz()

Every driver keeps a shadow of what it last read or wrote (value, time), so the
UI can show a deselected block (C5).  Conversions follow the register-map docs:
  TX  DAC code = 1200 + (TX_AMP - 8) x 30, 0.5 mV / LSB
  PLL f_bit = 8 x FCNT x f_ref / 2^14, VTUNE = code x 5.02 / 4096
  CDR f = 8 x FCNT x 60 MHz / 2^20
"""
from . import regmap
from .protocol import BlockMismatch, LinkError

ADC_V = 5.02 / 4096
F_SYS = regmap.PROTOCOL["clk_hz"]


class BlockDriver:
    NAME = None

    def __init__(self, link, calib=None):
        self.link = link
        self.rb = regmap.BLOCKS[self.NAME]
        self.shadow = {}                    # reg name -> (value, t)
        self.calib = dict(calib or {})

    # ---- access ----
    @property
    def clock(self):
        return self.link.clock

    def is_selected(self):
        try:
            return self.link.read_id() == self.rb.id
        except LinkError:
            return False

    def read(self, *names):
        names = names or tuple(r.name for r in self.rb.registers if r.access != "wo")
        vals = self.link.read_regs(self.rb, list(names))
        t = self.clock.now()
        for k, v in vals.items():
            self.shadow[k] = (v, t)
        return vals

    def get(self, name):
        return self.read(name)[name]

    def field(self, reg, fname, fresh=True):
        v = self.get(reg) if fresh or reg not in self.shadow else self.shadow[reg][0]
        return self.rb.reg(reg).field(fname).get(v)

    def write(self, name, value, verify=False):
        self.link.write_reg(self.rb, name, value, verify)
        r = self.rb.reg(name)
        if r.access == "rw":
            self.shadow[name] = (r.readback(value), self.clock.now())

    def set(self, verify=False, **regs):
        """set(CTRL={"CDR_EN": 1, "CSRC": "DAC_B"}, DACA=2650): fields by RMW, ints as values"""
        for name, v in regs.items():
            if isinstance(v, dict):
                nv = self.link.write_fields(self.rb, name, verify, **v)
                self.shadow[name] = (self.rb.reg(name).readback(nv), self.clock.now())
            else:
                self.write(name, int(v), verify)

    def pulse(self, reg, fname):
        self.link.pulse(self.rb, reg, fname)

    def decode(self, name, value=None):
        r = self.rb.reg(name)
        v = self.get(name) if value is None else value
        return {f.name: (f.label(f.get(v)) if f.enum else f.get(v)) for f in r.fields}

    def status(self):
        return self.decode("STATUS")

    def summary(self):
        """{label: text} for status displays (overridden per block)"""
        return {k: v for k, v in self.status().items()}


# ====================================================================== TX
class TxDriver(BlockDriver):
    NAME = "TX"
    SPEEDS = {"HS": 0, "FS": 1, "LS": 2, "FS_RATE": 3}
    before_start = None                     # two boards: Bench.interlock (SR14), called before driving

    @staticmethod
    def amp_code(tx_amp):
        return 1200 + (tx_amp - 8) * 30

    def start(self, pattern="TEST_PACKET", speed="HS", rpt=True, length=None, gap=None):
        if self.before_start is not None and not self.field("CTRL", "DRV_DIS", fresh=False):
            self.before_start(self)
        if length is not None:
            self.write("LEN", length)
        if gap is not None:
            self.write("GAP", gap)
        self.set(PATTERN={"PATTERN": pattern})
        ctrl = self.rb.reg("CTRL")
        v = ctrl.rmw_base(self.get("CTRL"))
        v = ctrl.field("GO").put(v, 0)
        v = ctrl.field("SPEED").put(v, self.SPEEDS[speed])
        v = ctrl.field("RPT").put(v, 1 if rpt else 0)
        self.write("CTRL", v)                                  # GO = 0 first: a clean rising edge
        self.write("CTRL", ctrl.field("GO").put(v, 1))

    PRESETS = ("hs_test_j", "hs_test_k", "hs_test_packet", "chirp_k", "fs_user", "ls_user", "se0_idle", "off")

    def preset(self, name):
        """T7 one-click settings"""
        if name not in self.PRESETS:
            raise ValueError("preset %r: one of %s" % (name, ", ".join(self.PRESETS)))
        self.stop()
        if name == "off":
            self.idle()
            self.write("TERM", 0)
            return
        self.set(CTRL={"DRV_DIS": 0, "SYNC_DIS": 0})
        if name in ("hs_test_j", "hs_test_k", "hs_test_packet", "se0_idle"):
            self.set(TERM={"DP_PULLUP_EN": 0, "HS_TERM_EN": 1, "FS_RX_EN": 0})
        if name == "hs_test_j":
            self.start("TEST_J", "HS", rpt=True, length=64, gap=0)
        elif name == "hs_test_k":
            self.start("TEST_K", "HS", rpt=True, length=64, gap=0)
        elif name == "hs_test_packet":
            self.start("TEST_PACKET", "HS", rpt=True, gap=256)
        elif name == "chirp_k":                                # device chirp: pull-up on, termination off
            self.set(TERM={"DP_PULLUP_EN": 1, "HS_TERM_EN": 0, "FS_RX_EN": 1})
            self.start("CHIRP_K", "HS", rpt=False, length=60000)
        elif name in ("fs_user", "ls_user"):
            self.set(TERM={"DP_PULLUP_EN": 0, "HS_TERM_EN": 0, "FS_RX_EN": 1})
            if "user_buffer" not in self.calib:
                from . import usb
                self.load_buffer(usb.sof(0x123))
            n = len(self.calib["user_buffer"])
            self.start("USER", "FS" if name == "fs_user" else "LS", rpt=True, length=n, gap=6000)

    def stop(self):
        self.set(CTRL={"GO": 0, "RPT": 0})

    def idle(self):
        """the TX interlock state: not transmitting, drivers clamped"""
        self.set(CTRL={"GO": 0, "RPT": 0, "DRV_DIS": 1})

    def load_buffer(self, data):
        if not 1 <= len(data) <= 64:
            raise ValueError("user buffer holds 1..64 bytes")
        self.write("BUF_ADDR", 0)
        frame = bytearray()
        a = self.rb.reg("BUF_DATA").addr
        for b in data:
            frame += bytes([0x57, a, b])
        self.link.t.write(frame)                               # one transfer, auto-increment
        self.calib["user_buffer"] = bytes(data)                # write-only: keep the shadow

    def set_amp(self, tx_amp):
        self.write("TRIM_TX", tx_amp, verify=True)

    def dac_override(self, code=None):
        """code (0.5 mV / LSB) or None to return to TX_AMP.  Safe order (plan 1.1 item 8):
        high byte with OVR_EN = 0, low byte, high byte with OVR_EN = 1"""
        if code is None:
            self.write("DAC", 0)
            return
        if not 0 <= code <= 4095:
            raise ValueError("DAC code 0..4095")
        hi = (code >> 8) & 0x0F
        addr = self.rb.reg("DAC").addr
        self.link.write_raw(addr + 1, hi)
        self.link.write_raw(addr, code & 0xFF)
        self.link.write_raw(addr + 1, hi | 0x80)
        self.shadow["DAC"] = (code | 0x8000, self.clock.now())

    def line_state(self):
        st = self.status()
        dp, dm = st["RXDP"], st["RXDM"]
        speed = self.field("CTRL", "SPEED")
        if dp and dm:
            return "SE1"
        if not dp and not dm:
            return "SE0"
        j = dm if speed == 2 else dp                           # LS: J = D- high
        return "J" if j else "K"

    def summary(self):
        v = self.read("CTRL", "PATTERN", "TRIM_TX", "DAC", "TERM", "STATUS", "PKT_CNT")
        dac = v["DAC"]
        code = dac & 0xFFF if dac & 0x8000 else self.amp_code(v["TRIM_TX"] & 0xF)
        return {"ctrl": self.decode("CTRL", v["CTRL"]), "pattern": self.decode("PATTERN", v["PATTERN"])["PATTERN"],
                "v_ctl_mV": code * 0.5, "term": self.decode("TERM", v["TERM"]),
                "status": self.decode("STATUS", v["STATUS"]), "pkt_cnt": v["PKT_CNT"]}


# ====================================================================== RX
class RxDriver(BlockDriver):
    NAME = "RX"
    SQ_RATIO = 0.093                        # simulated; replaced by the board calibration
    DC_RATIO = 0.475

    def trips_mv(self):
        v = self.read("DAC_SQ", "DAC_DC")
        return (v["DAC_SQ"] * self.calib.get("sq_ratio", self.SQ_RATIO),
                v["DAC_DC"] * self.calib.get("dc_ratio", self.DC_RATIO))

    def set_thresholds(self, v_sq=None, v_disc=None):
        if v_sq is not None:
            self.write("DAC_SQ", int(v_sq), verify=True)
        if v_disc is not None:
            self.write("DAC_DC", int(v_disc), verify=True)

    def counters(self):
        v = self.read("SQ_CNT", "DC_CNT")
        return v["SQ_CNT"], v["DC_CNT"]

    @staticmethod
    def delta16(new, old):
        return (new - old) & 0xFFFF

    def arm(self, trig="SQUELCH_FALL", pre=64):
        self.write("PRE", pre, verify=True)
        self.set(TRIG={"SRC": trig})
        self.pulse("TRIG", "ARM")

    def wait_done(self, timeout=10.0, poll=0.01):
        t_end = self.clock.now() + timeout
        while self.clock.now() < t_end:
            if self.status()["DONE"]:
                return True
            self.clock.sleep(poll)
        return False

    def capture(self, trig="SQUELCH_FALL", pre=64, timeout=10.0, verify=True):
        self.arm(trig, pre)
        if not self.wait_done(timeout):
            raise TimeoutError("no trigger within %.1f s" % timeout)
        aw = self.get("AW")
        meta = {"trig": trig, "pre": pre, "aw": aw, "trig_addr": self.get("TRIG_ADDR"),
                "tap_m": self.get("TAP_M"), "tap_s": self.get("TAP_S")}
        return self.link.dump(0, 1 << aw, verify=verify, block=self.rb), meta

    def summary(self):
        v = self.read("CTRL", "STATUS", "DAC_SQ", "DAC_DC", "SQ_CNT", "DC_CNT", "TAP_M", "TAP_S")
        sq, dc = (v["DAC_SQ"] * self.calib.get("sq_ratio", self.SQ_RATIO),
                  v["DAC_DC"] * self.calib.get("dc_ratio", self.DC_RATIO))
        return {"ctrl": self.decode("CTRL", v["CTRL"]), "status": self.decode("STATUS", v["STATUS"]),
                "v_sq_mV": v["DAC_SQ"], "sq_trip_mV": round(sq, 1), "v_disc_mV": v["DAC_DC"],
                "disc_trip_mV": round(dc, 1), "sq_cnt": v["SQ_CNT"], "dc_cnt": v["DC_CNT"],
                "tap_m": v["TAP_M"], "tap_s": v["TAP_S"]}


# ====================================================================== PLL
class PllDriver(BlockDriver):
    NAME = "PLL"
    REF_HZ = {0: 24e6, 1: 19.2e6}

    def f_ref(self, ext_hz=26e6):
        src = self.field("CTRL", "REFSRC")
        return self.REF_HZ.get(src, ext_hz)

    def f_bit(self, ext_hz=26e6, wait=False):
        if wait:
            self.clock.sleep(2.2 * self.rb.timing["fcnt_gate_ref_cycles"] / self.f_ref(ext_hz))
        return 8.0 * self.get("FCNT") * self.f_ref(ext_hz) / 16384.0

    def vtune_v(self):
        return self.get("ADC") * ADC_V

    def enable(self, on=True):
        self.set(CTRL={"PLL_EN": int(on)})

    def set_refsel(self, refsel, real26=False):
        rs = {"REF_19M2": 0, "REF_24M": 1, "REF_26M": 2}.get(refsel, refsel)
        self.write("REFSEL", int(rs) | (0x80 if real26 else 0), verify=True)

    def set_open_loop(self, on, dac_mv=None):
        if dac_mv is not None:
            self.write("DAC", int(dac_mv), verify=True)
        self.set(CTRL={"OPEN_LOOP": int(on)})

    def lol_clear(self):
        self.pulse("CTRL", "LOL_CLR")

    def lock_cycle(self, off_s=100e-6, settle_s=0.01):
        """PLL_EN 0 -> 1, returns (T_LOCK us, T_DLD us); 65535 = no lock"""
        self.enable(False)
        self.clock.sleep(off_s + 0.002)
        self.enable(True)
        self.clock.sleep(settle_s)
        v = self.read("T_LOCK", "T_DLD")
        return v["T_LOCK"], v["T_DLD"]

    def summary(self, ext_hz=26e6):
        v = self.read("CTRL", "REFSEL", "STATUS", "ADC", "FCNT", "T_LOCK", "T_DLD", "PHASE", "PH_ERR")
        ctrl = self.decode("CTRL", v["CTRL"])
        fref = self.REF_HZ.get(v["CTRL"] >> 2 & 3, ext_hz)
        return {"ctrl": ctrl, "refsel": self.decode("REFSEL", v["REFSEL"]), "status": self.decode("STATUS", v["STATUS"]),
                "f_bit_MHz": round(8.0 * v["FCNT"] * fref / 16384 / 1e6, 4), "vtune_V": round(v["ADC"] * ADC_V, 3),
                "t_lock_us": v["T_LOCK"], "t_dld_us": v["T_DLD"], "phase": self.decode("PHASE", v["PHASE"]),
                "ph_err": v["PH_ERR"]}


# ====================================================================== CDR
class CdrDriver(BlockDriver):
    NAME = "CDR"

    def gate_s(self):
        return self.rb.timing["fcnt_gate_clk60_cycles"] / F_SYS

    def freq_hz(self, wait=True):
        if wait:
            self.clock.sleep(2.2 * self.gate_s())
        return 8.0 * self.get("FCNT") * F_SYS / (1 << 20)

    def ppm(self, wait=True):
        return (self.freq_hz(wait) / 480e6 - 1) * 1e6

    def enable(self, on=True):
        self.set(CTRL={"CDR_EN": int(on)})

    def set_data_source(self, src):
        """'sma', 'fpga' (pattern, EP57 D1) or 'rx' (RX loop, EP57 D2)"""
        self.set(CTRL={"DSRC_FPGA": int(src == "fpga"), "DSRC_RX": int(src == "rx")})

    def set_coarse_source(self, src):
        self.set(CTRL={"CSRC": {"open": "OPEN", "ext": "EXT", "pll": "EXT", "dac": "DAC_B"}.get(src, src)})

    def set_va(self, mv):
        self.write("DACA", max(0, min(4095, int(mv))), verify=True)

    def set_coarse(self, mv):
        self.write("DACB", max(0, min(4095, int(mv))), verify=True)

    def set_idly(self, tap):
        self.write("IDLY", int(tap), verify=True)

    def set_txmode(self, mode, txlen=None, txgap=None):
        if txlen is not None:
            self.write("TXLEN", txlen)
        if txgap is not None:
            self.write("TXGAP", txgap)
        self.set(TXMODE={"TXMODE": mode})

    def clear(self):
        self.pulse("CTRL", "CLR")

    def counters(self, wait=True):
        if wait:
            self.clock.sleep(5 * self.rb.timing["snapshot_us"] * 1e-6 + 0.002)
        v = self.read("TXPKT", "RXPKT", "RXOK", "LOSTS", "LOSTMAX", "LOSTMIN", "PBITS", "PERR")
        return {k.lower(): x for k, x in v.items()}

    @staticmethod
    def ber(pbits, perr):
        """(bits, errors, BER or None, 95 % upper bound when error-free)"""
        bits = 8 * pbits
        err = perr / 3.0                    # PRBS7 self-synchronising checker: 3 per error
        if bits == 0:
            return bits, err, None, None
        return bits, err, (err / bits if err else 0.0), (3.0 / bits if not err else None)

    def summary(self):
        v = self.read("CTRL", "TXMODE", "IDLY", "DACA", "DACB", "STATUS", "ADC", "FCNT")
        f = 8.0 * v["FCNT"] * F_SYS / (1 << 20)
        c = self.counters(wait=False)
        return {"ctrl": self.decode("CTRL", v["CTRL"]), "txmode": self.decode("TXMODE", v["TXMODE"])["TXMODE"],
                "idly": v["IDLY"], "v_a_mV": v["DACA"], "v_coarse_mV": v["DACB"],
                "status": self.decode("STATUS", v["STATUS"]), "cdr_ch_out_V": round(v["ADC"] * ADC_V, 3),
                "clk_rx_MHz": round(f / 1e6, 4), "ppm": round((f / 480e6 - 1) * 1e6, 1) if f else None,
                "counters": c}


DRIVERS = {"TX": TxDriver, "RX": RxDriver, "PLL": PllDriver, "CDR": CdrDriver}


def driver_for(link, calib=None):
    """driver of the block the switches currently select"""
    b = link.identify()
    return DRIVERS[b.name](link, calib)


def wait_for_block(link, name, prompt=None, timeout=120.0, poll=0.1):
    """guided block switch (C4): ask for SW1:SW0 and wait until ID matches"""
    want = regmap.BLOCKS[name]
    if prompt:
        prompt("Set SW1:SW0 = %d%d (%s block)" % (want.sw >> 1, want.sw & 1, name))
    t_end = link.clock.now() + timeout
    while link.clock.now() < t_end:
        try:
            if link.read_id() == want.id:
                return DRIVERS[name](link)
        except LinkError:
            try:
                link.resync()
            except LinkError:
                pass
        link.clock.sleep(poll)
    raise BlockMismatch(want, link.read_id())

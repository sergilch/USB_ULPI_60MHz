"""afebench.sweeps - automatic functions of one block (SOFTWARE_PLAN.md section 3)

Every function takes a Session (guided block switch, operator, limits, calibration)
and returns a Result (table + derived values + verdicts), saved by the caller.

  TX   T7 tx_preset, T8 tx_amp_steps
  RX   X4/X5/X7/X12 rx_capture_decode, X8 rx_counter_rates, X9 squelch_sweep,
       X10 disc_sweep, X-1 part: rx_tap_sweep
  PLL  P5 pll_vco_curve, P6 pll_lock_stats, P7 pll_reference_cases,
       P8 pll_phase_stats, P9 pll_stability
  CDR  D5 cdr_freq_cal, D6 cdr_tuning_curve, D7 cdr_packet_test, D8 cdr_ber,
       D9 cdr_bathtub
The sequences follow the board host scripts (pll_host.py sweep / lock,
cdr_host.py cal / sweep / packets / ber / eye, rx_host.py sweep-sq) and restore
the registers they change unless a calibration result is applied on purpose.
"""
import math
import os

from . import rxdecode, usb

TICK = 1 / 60e6
F_HS = 480e6


# ---------------------------------------------------------------- helpers
def crossing(xs, ys, target):
    """x where y crosses target (linear interpolation), and the local slope dy/dx"""
    for i in range(1, len(xs)):
        y0, y1 = ys[i - 1], ys[i]
        if (y0 - target) * (y1 - target) <= 0 and y1 != y0:
            x = xs[i - 1] + (target - y0) * (xs[i] - xs[i - 1]) / (y1 - y0)
            return x, (y1 - y0) / (xs[i] - xs[i - 1])
    return None, None


def linfit(xs, ys):
    n = len(xs)
    if n < 2:
        return 0.0, ys[0] if ys else 0.0
    mx, my = sum(xs) / n, sum(ys) / n
    sxx = sum((x - mx) ** 2 for x in xs)
    if sxx == 0:
        return 0.0, my
    k = sum((x - mx) * (y - my) for x, y in zip(xs, ys)) / sxx
    return k, my - k * mx


def stats(v):
    if not v:
        return dict(n=0, min=None, mean=None, max=None, std=None)
    m = sum(v) / len(v)
    sd = (sum((x - m) ** 2 for x in v) / (len(v) - 1)) ** 0.5 if len(v) > 1 else 0.0
    return dict(n=len(v), min=min(v), mean=m, max=max(v), std=sd)


def tx_cycle_s(pattern, speed, length, gap, sync=True, user=b""):
    """nominal TX packet period: line bits of tx_seq.v + GAP ticks (+ a few ticks pipeline)"""
    rate = {0: 480e6, 1: 12e6, 2: 1.5e6, 3: 12e6}[speed]
    pkt = usb.tx_packet(pattern, length, user)
    if pkt is None:
        nbits = max(1, length) * 8
    else:
        nbits = len(usb.line_bits(pkt, hs=speed == 0, sync=sync))
    return nbits / rate + (gap + 4) * TICK


# ====================================================================== TX
def tx_preset(s, name):
    """T7 presets; returns a Result listing what was set"""
    tx = s.block("TX")
    r = s.new_result("T7", "TX preset %s" % name, block="TX", settings={"preset": name})
    tx.preset(name)
    r.derive("registers", {k: v[0] for k, v in tx.shadow.items()})
    return r


def tx_dac(s, code=None, amp=None, expert=False):
    """T3: TX_AMP (0..15) or the DAC override (0.5 mV / LSB, safe byte order), clamped to
    the TX_AMP range 960..1410 unless expert; code=None and amp=None: back to TX_AMP"""
    tx = s.block("TX")
    r = s.new_result("T3", "TX amplitude", block="TX", settings=dict(code=code, amp=amp, expert=expert))
    if amp is not None:
        tx.set_amp(int(amp))
    if code is not None:
        lo, hi = (0, 4095) if expert else (tx.amp_code(0), tx.amp_code(15))
        if not lo <= code <= hi:
            raise ValueError("DAC code %d outside %d..%d (expert=True unlocks 0..4095)" % (code, lo, hi))
        tx.dac_override(int(code))
    elif amp is None:
        tx.dac_override(None)
    v = tx.read("TRIM_TX", "DAC")
    eff = v["DAC"] & 0xFFF if v["DAC"] & 0x8000 else tx.amp_code(v["TRIM_TX"] & 0xF)
    r.derive("override", bool(v["DAC"] & 0x8000))
    r.derive("dac_code", eff)
    r.derive("v_ctl_mV", eff * 0.5)
    r.derive("amplitude_pct", round(100.0 * eff / 1200, 1))
    return r


def tx_amp_steps(s, amps=tuple(range(16)), dwell=0.5, start=True, measure=True, what="amplitude"):
    """T8: step TX_AMP; per step the V_CTL code and optionally an [M] reading:
    what = 'amplitude' (HS amplitude, scope) or 'v_ctl' (V_CTL with a DMM, T9 step 4:
    judged against the code table)"""
    tx = s.block("TX")
    r = s.new_result("T8", "TX_AMP steps (%s)" % what, block="TX",
                     settings=dict(amps=list(amps), dwell=dwell, what=what),
                     columns=["tx_amp", "dac_code", "v_ctl_mV", "measured_mV"])
    old = tx.get("TRIM_TX")
    if start and not tx.status()["SEQ_BUSY"]:
        tx.set(TERM={"HS_TERM_EN": 1})
        tx.start("TEST_PACKET", "HS", rpt=True)
    for a in amps:
        tx.set_amp(a)
        s.clock.sleep(dwell)
        if not measure:
            m = None
        elif what == "v_ctl":
            m = s.measure("tx.v_ctl", "V_CTL at TX_AMP = %d (DMM)" % a, "mV")
        else:
            m = s.measure("tx.amplitude", "HS amplitude at TX_AMP = %d (scope at J2)" % a, "mV")
        code = tx.amp_code(a)
        r.add(a, code, code * 0.5, m)
    tx.set_amp(old)
    ms = [(row[1], row[3]) for row in r.rows if row[3] is not None]
    if what == "v_ctl":
        dev = [100.0 * (v / (c * 0.5) - 1) for c, v in ms if c]
        worst = max(dev, key=abs) if dev else None
        r.derive("v_ctl_worst_dev_pct", worst)
        r.judge("tx.bias.v_ctl_table", worst)
        return r
    if len(ms) >= 2:
        k, b = linfit([c for c, _ in ms], [v for _, v in ms])
        r.derive("amp_mV_per_code", k)
        r.derive("amp_offset_mV", b)
        s.cal.set("tx.amp_mV_per_code", k, "T8")
    return r


# ====================================================================== RX
def rx_counter_rates(s, dwell=1.0):
    """X8: SQ_CNT / DC_CNT rates with 16-bit wrap handling"""
    rx = s.block("RX")
    r = s.new_result("X8", "RX counter rates", block="RX", settings=dict(dwell=dwell))
    c0 = rx.counters()
    t0 = s.clock.now()
    s.clock.sleep(dwell)
    c1 = rx.counters()
    dt = s.clock.now() - t0
    sq, dc = rx.delta16(c1[0], c0[0]), rx.delta16(c1[1], c0[1])
    r.derive("sq_count", sq)
    r.derive("dc_count", dc)
    r.derive("sq_per_s", sq / dt)
    r.derive("dc_per_s", dc / dt)
    if sq / dt * 2 > 65535 / dt:
        r.note("more than 32768 events per interval: the 16-bit counter may have wrapped; shorten dwell")
    return r


def _threshold_sweep(s, kind, start, stop, step, dwell, amplitude_mV, apply, target_mV):
    func, reg, ckey, lkey = {"sq": ("X9", "DAC_SQ", "rx.sq_ratio", "rx.squelch.trip"),
                             "dc": ("X10", "DAC_DC", "rx.dc_ratio", "rx.disc.trip")}[kind]
    rx = s.block("RX")
    title = "squelch sweep" if kind == "sq" else "disconnect sweep"
    r = s.new_result(func, title, block="RX", columns=["code_mV", "count", "per_s"],
                     settings=dict(start=start, stop=stop, step=step, dwell=dwell))
    old = rx.get(reg)
    rx.set(CTRL={"RX_EN": 1})
    if amplitude_mV is None:
        amplitude_mV = s.measure("line.hs_amplitude", "HS amplitude of the source at the RX input "
                                    "(scope, differential peak)", "mV")
    r.settings["amplitude_mV"] = amplitude_mV
    last_hit, first_zero = None, None
    for code in range(start, stop + 1, step):
        rx.write(reg, code, verify=True)
        s.clock.sleep(0.002)
        c0 = rx.counters()
        s.clock.sleep(dwell)
        c1 = rx.counters()
        i = 0 if kind == "sq" else 1
        n = rx.delta16(c1[i], c0[i])
        r.add(code, n, n / dwell)
        if n > 0:
            last_hit, first_zero = code, None
        elif last_hit is not None and first_zero is None:
            first_zero = code
    rx.write(reg, old, verify=True)
    if last_hit is None:
        r.note("no events counted: is a source sending HS packets on the line?")
        r.judge(lkey, None)
        return r
    if first_zero is None:
        r.note("still counting at the last code: the trip is above the sweep range "
               "(lower the amplitude, e.g. with the TX DAC override)")
        r.judge(lkey, None)
        return r
    trip_code = (last_hit + first_zero) / 2.0
    r.derive("trip_code_mV", trip_code)
    if not amplitude_mV:
        r.note("no source amplitude: the trip code is found, the scale factor is not")
        r.judge(lkey, None)
        return r
    ratio = amplitude_mV / trip_code
    r.derive("ratio", ratio)
    r.derive("trip_at_code_mV", ratio * old)
    target_code = int(round(target_mV / ratio))
    r.derive("code_for_%d_mV" % target_mV, target_code)
    s.cal.set(ckey, ratio, func)
    rx.calib[ckey.split(".")[1]] = ratio
    r.judge(lkey, ratio * old, "trip at the current code %d" % old)
    if apply:
        rx.write(reg, max(0, min(4095, target_code)), verify=True)
        s.cal.set("rx.v_sq_code" if kind == "sq" else "rx.v_disc_code", target_code, func)
        r.note("%s set to %d (%d mV trip)" % (reg, target_code, target_mV))
    return r


def squelch_sweep(s, start=1000, stop=2000, step=20, dwell=0.1, amplitude_mV=None, apply=False, target_mV=125):
    """X9: count squelch falls per V_SQ code; trip code -> scale factor (calibration DB)"""
    return _threshold_sweep(s, "sq", start, stop, step, dwell, amplitude_mV, apply, target_mV)


def disc_sweep(s, start=1000, stop=2400, step=20, dwell=0.1, amplitude_mV=None, apply=False, target_mV=575):
    """X10: the same with V_DISC / DC_CNT (source about 800 mV: no far-end termination)"""
    return _threshold_sweep(s, "dc", start, stop, step, dwell, amplitude_mV, apply, target_mV)


def expected_packets(s, expect):
    """'test_packet' | 'tx_shadow' | 'prbs7:N' | list of hex strings / bytes"""
    if expect is None:
        return None
    if expect == "test_packet":
        return [usb.TEST_PACKET]
    if expect == "tx_shadow":
        buf = s.driver("TX").calib.get("user_buffer")
        return [buf] if buf else None
    if isinstance(expect, str) and expect.startswith("prbs7:"):
        return [usb.prbs7_packet(int(expect.split(":")[1]))]
    return [bytes.fromhex(e) if isinstance(e, str) else bytes(e) for e in expect]


def rx_capture_decode(s, trig="SQUELCH_FALL", pre=64, expect="test_packet", verify=True, timeout=10.0,
                      save_capture=True, speed="HS"):
    """X4 capture + X5 decode + X7 compare + X12 digital eye + interleave skew.
    speed FS / LS: the FS / LS decoder (X5 extension), no eye / interleave"""
    rx = s.block("RX")
    r = s.new_result("X4", "RX capture and decode", block="RX",
                     settings=dict(trig=trig, pre=pre, expect=expect, speed=speed),
                     columns=["t_ns", "pid", "status", "n_bytes", "t_on_ns", "t_off_ns", "match", "bit_errors"])
    try:
        words, meta = rx.capture(trig, pre, timeout, verify=verify)
    except TimeoutError:
        r.note("no trigger (%s) within %.1f s: is a source sending?" % (trig, timeout))
        r.derive("packets", 0)
        r.derive("crc_errors", None)
        r.judge("rx.capture.crc_errors", None)
        r.words, r.meta = [], {}
        return r
    if save_capture and s.outdir:
        os.makedirs(s.outdir, exist_ok=True)
        path = os.path.join(s.outdir, "capture_%s_%d.txt" % (s.serial, len(s.results)))
        rxdecode.save(path, words, dict(tap_m=meta["tap_m"], tap_s=meta["tap_s"], pre=pre, trig=trig, speed=speed))
        r.files.append(os.path.basename(path))
        r.derive("capture_file", path)
    return _decode_into(s, r, words, meta, expect, speed)


def _decode_into(s, r, words, meta, expect, speed="HS"):
    res = rxdecode.analyse(words, meta) if speed == "HS" else rxdecode.analyse_fsls(words, meta, speed)
    exp = expected_packets(s, expect)
    cmp = rxdecode.compare(res, exp) if exp else None
    for i, p in enumerate(res):
        m = cmp["packets"][i] if cmp else None
        r.add(p["t_ns"], p["pid"], p["status"], len(p["bytes"]) if p["bytes"] else 0, p["t_on_ns"], p["t_off_ns"],
              m["match"] if m else None, m["bit_errors"] if m else None)
    crc_err = sum(1 for p in res if p["bytes"] and "error" in p["status"])
    r.derive("packets", len(res))
    r.derive("crc_errors", crc_err)
    ton = [p["t_on_ns"] for p in res if p["t_on_ns"] is not None]
    toff = [p["t_off_ns"] for p in res if p["t_off_ns"] is not None]
    if ton:
        r.derive("t_on_ns", stats(ton))
    if toff:
        r.derive("t_off_ns", stats(toff))
    if cmp:
        r.derive("matched", cmp["found"])
        r.derive("bit_errors", cmp["bit_errors"])
    if speed == "HS":
        r.derive("eye", rxdecode.digital_eye(words, meta))
        r.derive("interleave", rxdecode.interleave(words, meta))
    else:
        rates = [p["rate_mbps"] for p in res if p.get("rate_mbps")]
        if rates:
            r.derive("rate_mbps", stats(rates))
    if not res:
        r.note("no packets in the capture")
    r.judge("rx.capture.crc_errors", crc_err if res else None)
    r.words, r.meta = words, meta
    return r


def rx_tap_sweep(s, taps=range(0, 16), expect="test_packet", pre=64, apply=True):
    """X-1 tap optimisation: TAP_S per tap: decode errors + interleave odd fraction;
    best = error-free tap with the fraction nearest 0.5 (slave 0.52 ns behind master)"""
    rx = s.block("RX")
    r = s.new_result("X1T", "RX TAP_S sweep", block="RX", settings=dict(taps=list(taps)),
                     columns=["tap_s", "packets", "matched", "bit_errors", "crc_errors", "odd_fraction", "skew_ps"])
    old = rx.get("TAP_S")
    exp = expected_packets(s, expect)
    for t in taps:
        rx.write("TAP_S", t, verify=True)
        words, meta = rx.capture("SQUELCH_FALL", pre, verify=False)
        res = rxdecode.analyse(words, meta)
        c = rxdecode.compare(res, exp) if exp else dict(found=None, bit_errors=None)
        il = rxdecode.interleave(words, meta)
        crc = sum(1 for p in res if p["bytes"] and "error" in p["status"])
        r.add(t, len(res), c["found"], c["bit_errors"], crc, il["odd_fraction"], il["skew_ps"])
    ok = [row for row in r.rows if row[1] and row[4] == 0 and (row[3] in (0, None)) and row[5] is not None]
    if ok:
        best = min(ok, key=lambda row: abs(row[5] - 0.5))[0]
        r.derive("best_tap_s", best)
        est = [row for row in r.rows if row[0] == best]
        r.derive("odd_fraction_at_best", est[0][5])
        if apply:
            rx.write("TAP_S", best, verify=True)
            s.cal.set("rx.tap_s", best, "X-1")
        else:
            rx.write("TAP_S", old, verify=True)
    else:
        rx.write("TAP_S", old, verify=True)
        r.note("no error-free tap")
    return r


# ====================================================================== PLL
def pll_vco_curve(s, start=0, stop=4095, step=50, ext_hz=26e6):
    """P5: open-loop f(VTUNE), 480 MHz point, Kvco (pll_host.py sweep)"""
    pll = s.block("PLL")
    r = s.new_result("P5", "VCO tuning curve", block="PLL", columns=["v_dac", "v_tune", "f_hz"],
                     settings=dict(start=start, stop=stop, step=step))
    ctrl0 = pll.get("CTRL")
    dac0 = pll.get("DAC")
    fref = pll.REF_HZ.get((ctrl0 >> 2) & 3, ext_hz)
    pll.set(CTRL={"PLL_EN": 1, "OPEN_LOOP": 1})
    for code in range(start, stop + 1, step):
        pll.write("DAC", code)
        s.clock.sleep(0.003)                       # settle + > 2 FCNT gates (2 x 0.68 ms)
        v = pll.read("FCNT", "ADC")
        r.add(code / 1000.0, v["ADC"] * 5.02 / 4096, 8.0 * v["FCNT"] * fref / 16384)
    pll.write("DAC", dac0)
    pll.write("CTRL", pll.rb.reg("CTRL").rmw_base(ctrl0))
    vt, f = r.column("v_tune"), r.column("f_hz")
    v480, k = crossing(vt, f, F_HS)
    r.derive("v480_V", v480)
    r.derive("kvco_MHz_per_V", k / 1e6 if k else None)
    r.derive("f_min_MHz", min(f) / 1e6)
    r.derive("f_max_MHz", max(f) / 1e6)
    r.judge("pll.vco.v480", v480)
    r.judge("pll.vco.kvco", k / 1e6 if k else None)
    if v480 is None:
        r.note("480 MHz not reached: the curve misses it; adjust C_P (pll_board.md 10.3)")
    else:
        s.cal.set("pll.v480_V", v480, "P5")
        lim = s.limits["pll.vco.v480"]
        if lim.verdict(v480) != "pass":
            r.note("480 MHz outside 2.6-3.5 V: change C_P (pll_board.md 10.3)")
    return r


def pll_lock_stats(s, n=50, off_us=100.0, settle_s=0.01):
    """P6: n PLL_EN cycles -> T_LOCK / T_DLD statistics (pll_host.py lock)"""
    pll = s.block("PLL")
    r = s.new_result("P6", "PLL lock time statistics", block="PLL", columns=["k", "t_lock_us", "t_dld_us"],
                     settings=dict(n=n, off_us=off_us))
    pll.set(CTRL={"OPEN_LOOP": 0})
    for k in range(n):
        tl, td = pll.lock_cycle(off_us * 1e-6, settle_s)
        r.add(k, tl, td)
    tl = [x for x in r.column("t_lock_us") if x != 0xFFFF]
    td = [x for x in r.column("t_dld_us") if x != 0xFFFF]
    r.derive("lock_rate", len(tl) / n if n else None)
    r.derive("t_lock", stats(tl))
    r.derive("t_dld", stats(td))
    r.derive("hist_t_lock", _hist(tl, 2))
    r.judge("pll.lock.t_lock", min(tl) if tl else None, "T_LOCK min")
    r.judge("pll.lock.t_lock", max(tl) if tl else None, "T_LOCK max")
    if len(tl) < n:
        r.note("%d of %d cycles did not lock" % (n - len(tl), n))
    return r


def _hist(v, width):
    h = {}
    for x in v:
        b = int(x // width) * width
        h[b] = h.get(b, 0) + 1
    return dict(sorted(h.items()))


def pll_reference_cases(s, ext_hz=26e6, settle_s=0.02, include_ext=True):
    """P7: 24 MHz, 19.2 MHz, 26 MHz (no lock, refsel_err), 26 MHz REAL26 (lock)"""
    pll = s.block("PLL")
    r = s.new_result("P7", "PLL reference cases", block="PLL",
                     columns=["case", "refsrc", "refsel", "real26", "locked", "refsel_err", "fcnt", "f_MHz", "vtune_V"],
                     settings=dict(ext_hz=ext_hz))
    ctrl0, refsel0 = pll.get("CTRL"), pll.get("REFSEL")
    cases = [("24M", "OSC_24M", "REF_24M", False, "pll.lock.fcnt_24m"),
             ("19M2", "OSC_19M2", "REF_19M2", False, "pll.lock.fcnt_19m2")]
    if include_ext:
        cases += [("26M", "SMA", "REF_26M", False, "pll.ref26.f_vco"),
                  ("26M_REAL26", "SMA", "REF_26M", True, None)]
    ext_ok = True
    for name, src, sel, r26, key in cases:
        if src == "SMA" and ext_ok and name == "26M":
            ext_ok = s.op.confirm("Connect a %.4g MHz reference to the PLL SMA input (J3)" % (ext_hz / 1e6))
        if src == "SMA" and not ext_ok:
            r.note("%s skipped: no external reference" % name)
            continue
        pll.set(CTRL={"PLL_EN": 1, "OPEN_LOOP": 0, "REFSRC": src})
        pll.set_refsel(sel, real26=r26)
        pll.enable(False)
        s.clock.sleep(0.002)
        pll.enable(True)
        s.clock.sleep(settle_s)
        st = pll.status()
        fref = pll.REF_HZ.get(pll.rb.reg("CTRL").field("REFSRC").code(src), ext_hz)
        fc = pll.get("FCNT")
        f = 8.0 * fc * fref / 16384
        vt = pll.vtune_v()
        r.add(name, src, sel, int(r26), st["PLL_LOCK"], st["REFSEL_ERR"], fc, round(f / 1e6, 4), round(vt, 3))
        if name == "24M":
            r.judge(key, fc)
            r.judge("pll.lock.vtune_24m", vt)
        elif name == "19M2":
            r.judge(key, fc)
        elif name == "26M":
            r.judge(key, f / 1e6)
            if st["PLL_LOCK"] or not st["REFSEL_ERR"]:
                r.note("26 MHz without REAL26: lock = %d, refsel_err = %d (expected 0 / 1)"
                       % (st["PLL_LOCK"], st["REFSEL_ERR"]))
                r.verdicts.append(dict(key="pll.ref26.no_lock", label="no lock + refsel_err expected",
                                       value=st["PLL_LOCK"], unit="", verdict="fail", window="0", src="pll_board.md 10.6"))
        elif name == "26M_REAL26" and not st["PLL_LOCK"]:
            r.note("26 MHz with REAL26 did not lock")
            r.verdicts.append(dict(key="pll.ref26.real26_lock", label="lock with REAL26", value=0, unit="",
                                   verdict="fail", window="1", src="pll_board.md 10.6"))
    pll.write("REFSEL", refsel0)
    pll.write("CTRL", pll.rb.reg("CTRL").rmw_base(ctrl0))
    return r


def pll_phase_stats(s, n=50, off_us=100.0):
    """P8: PHASE after n restarts (histogram), PH_ERR = 0"""
    pll = s.block("PLL")
    r = s.new_result("P8", "PLL restart phase statistics", block="PLL", columns=["k", "phase", "valid"],
                     settings=dict(n=n))
    for k in range(n):
        pll.lock_cycle(off_us * 1e-6, 0.01)
        ph = pll.decode("PHASE")
        r.add(k, ph["PHASE"], ph["VALID"])
    phe = pll.get("PH_ERR")
    vals = [row[1] for row in r.rows if row[2]]
    h = {}
    for v in vals:
        h[v] = h.get(v, 0) + 1
    r.derive("histogram", dict(sorted(h.items())))
    r.derive("valid", len(vals))
    r.derive("ph_err", phe)
    r.judge("pll.phase.ph_err", phe)
    return r


def pll_stability(s, duration=60.0, interval=1.0, ext_hz=26e6):
    """P9: FCNT log -> mean, standard deviation, drift (ppm / min)"""
    pll = s.block("PLL")
    r = s.new_result("P9", "PLL frequency stability", block="PLL", columns=["t_s", "fcnt", "f_hz", "vtune_V"],
                     settings=dict(duration=duration, interval=interval))
    fref = pll.f_ref(ext_hz)
    t0 = s.clock.now()
    while s.clock.now() - t0 < duration:
        v = pll.read("FCNT", "ADC")
        r.add(round(s.clock.now() - t0, 3), v["FCNT"], 8.0 * v["FCNT"] * fref / 16384, v["ADC"] * 5.02 / 4096)
        s.clock.sleep(interval)
    f = r.column("f_hz")
    st = stats(f)
    k, _ = linfit(r.column("t_s"), f)
    r.derive("f_mean_MHz", st["mean"] / 1e6)
    r.derive("f_std_ppm", st["std"] / F_HS * 1e6)
    r.derive("f_offset_ppm", (st["mean"] / F_HS - 1) * 1e6)
    r.derive("drift_ppm_per_min", k * 60 / F_HS * 1e6)
    r.note("FCNT resolution: %.0f ppm per count" % (1e6 / 40960))
    return r


# ====================================================================== CDR
def _cdr_free(cdr):
    cdr.set_txmode("IDLE")
    cdr.enable(True)


def cdr_freq_cal(s, target=480e6, tol_ppm=200.0, apply=True, max_iter=12):
    """D5: secant search on V_A to the target with a free-running VCO (cdr_host.py cal)"""
    cdr = s.block("CDR")
    r = s.new_result("D5", "CDR frequency calibration", block="CDR", columns=["iter", "va_mV", "f_hz", "ppm"],
                     settings=dict(target=target, tol_ppm=tol_ppm))
    _cdr_free(cdr)
    va0 = cdr.get("DACA")
    va = va0
    pts = []
    done = None
    for i in range(max_iter):
        cdr.set_va(va)
        f = cdr.freq_hz()
        ppm = (f / target - 1) * 1e6
        r.add(i, va, f, round(ppm, 1))
        pts.append((va, f))
        if abs(ppm) < tol_ppm:
            done = (va, ppm)
            break
        if len(pts) >= 2 and pts[-1][1] != pts[-2][1]:
            (v1, f1), (v2, f2) = pts[-2], pts[-1]
            va = int(round(v2 + (target - f2) * (v2 - v1) / (f2 - f1)))
        else:
            va += 200 if f > target else -200
        if not 0 <= va <= 4095:
            r.note("V_A out of range: trim the coarse input (DAC B / CDR_V_IN_2) first")
            break
    if done:
        r.derive("va_mV", done[0])
        r.derive("ppm", done[1])
        r.judge("cdr.cal.ppm", done[1])
        if apply:
            s.cal.set("cdr.va_480_mV", done[0], "D5")
        else:
            cdr.set_va(va0)
    else:
        cdr.set_va(va0)
        r.judge("cdr.cal.ppm", None)
        if not r.notes:
            r.note("no convergence")
    return r


def cdr_tuning_curve(s, what="coarse", start=2000, stop=4000, step=100):
    """D6: coarse (CSRC = DAC_B, DAC B) or V_A sweep: f, CDR_CH_OUT, slope, 480 MHz point"""
    cdr = s.block("CDR")
    reg = "DACB" if what == "coarse" else "DACA"
    r = s.new_result("D6", "CDR tuning curve (%s)" % what, block="CDR",
                     columns=["%s_mV" % ("coarse" if what == "coarse" else "va"), "f_Hz", "cdr_ch_out_V"],
                     settings=dict(what=what, start=start, stop=stop, step=step))
    ctrl0, v0 = cdr.get("CTRL"), cdr.get(reg)
    _cdr_free(cdr)
    if what == "coarse":
        cdr.set_coarse_source("DAC_B")
    for v in range(start, stop + 1, step):
        cdr.write(reg, v, verify=True)
        s.clock.sleep(0.005)
        f = cdr.freq_hz()
        r.add(v, round(f, 1), round(cdr.get("ADC") * 5.02 / 4096, 4))
    cdr.write(reg, v0)
    cdr.write("CTRL", cdr.rb.reg("CTRL").rmw_base(ctrl0))
    xs, fs = r.columns and [x / 1000.0 for x in r.column(r.columns[0])], r.column("f_Hz")
    x480, k = crossing(xs, fs, F_HS)
    kfit, _ = linfit(xs, fs)
    r.derive("v480_V", x480)
    r.derive("slope_MHz_per_V", (k if k else kfit) / 1e6)
    if what == "coarse":
        r.judge("cdr.coarse.v480", x480)
        r.judge("cdr.coarse.slope", (k if k else kfit) / 1e6)
    else:
        r.judge("cdr.va.slope", (k if k else kfit) / 1e6)
    return r


def cdr_packet_test(s, length=32, gap=15, duration=2.0, detune_pct=(0.0, -0.5, 0.5)):
    """D7: TXPKT / RXPKT / RXOK and SYNC bits lost per V_A detuning (cdr_host.py packets)"""
    cdr = s.block("CDR")
    r = s.new_result("D7", "CDR packet lock test", block="CDR",
                     columns=["detune_pct", "va_mV", "txpkt", "rxpkt", "rxok", "missing", "lost_mean", "lostmax", "lostmin"],
                     settings=dict(length=length, gap=gap, duration=duration, detune_pct=list(detune_pct)))
    va0 = cdr.get("DACA")
    cdr.enable(True)
    cdr.set_data_source("fpga")
    for d in detune_pct:
        va = int(round(va0 * (1 + d / 100.0)))
        cdr.set_va(va)
        cdr.set_txmode("HS_PACKETS", txlen=length, txgap=gap)
        s.clock.sleep(0.05)
        cdr.set_txmode("IDLE")
        s.clock.sleep(0.01)
        cdr.clear()
        cdr.set_txmode("HS_PACKETS")
        s.clock.sleep(duration)
        cdr.set_txmode("IDLE")
        s.clock.sleep(0.01)
        k = cdr.counters()
        n = max(k["rxpkt"], 1)
        r.add(d, va, k["txpkt"], k["rxpkt"], k["rxok"], k["txpkt"] - k["rxok"], round(k["losts"] / n, 2),
              k["lostmax"], k["lostmin"])
    cdr.set_va(va0)
    miss = max(r.column("missing"))
    lmax = max(r.column("lostmax"))
    r.derive("missing_max", miss)
    r.derive("lostmax", lmax)
    r.judge("cdr.packets.missing", miss)
    r.judge("cdr.packets.sync_lost", lmax)
    return r


def cdr_ber(s, duration=60.0, mode="PRBS7"):
    """D8: PRBS7 (or clock) BER with the 95 % bound when error-free"""
    cdr = s.block("CDR")
    r = s.new_result("D8", "CDR BER test", block="CDR", settings=dict(duration=duration, mode=mode))
    cdr.enable(True)
    cdr.set_data_source("fpga")
    cdr.set_txmode(mode)
    s.clock.sleep(0.01)
    cdr.clear()
    s.clock.sleep(duration)
    k = cdr.counters()
    bits, err, ber, bound = cdr.ber(k["pbits"], k["perr"])
    sync = cdr.status()["PRBS_SYNC"]
    cdr.set_txmode("IDLE")
    r.derive("bits", bits)
    r.derive("errors", err)
    r.derive("ber", ber)
    r.derive("ber_95_upper", bound)
    r.derive("prbs_sync", sync)
    r.judge("cdr.ber.errors", err if bits else None)
    if duration < 60:
        r.note("shorter than the 60 s of cdr_board.md 10.6")
    if not bits:
        r.note("no PRBS bits checked: CDR not locked?")
    return r


def cdr_bathtub(s, dwell=0.5, taps=range(32), apply=True):
    """D9: BER per IDELAY tap; the eye centre (middle of the longest error-free run) is written back"""
    cdr = s.block("CDR")
    r = s.new_result("D9", "CDR bathtub", block="CDR", columns=["tap", "ps", "bits", "errors", "ber"],
                     settings=dict(dwell=dwell))
    idly0 = cdr.get("IDLY")
    cdr.enable(True)
    cdr.set_data_source("fpga")
    cdr.set_txmode("PRBS7")
    for t in taps:
        cdr.set_idly(t)
        s.clock.sleep(0.002)
        cdr.clear()
        s.clock.sleep(dwell)
        k = cdr.counters()
        bits, err, ber, _ = cdr.ber(k["pbits"], k["perr"])
        r.add(t, t * 78.125, bits, err, ber if ber is not None else None)
    cdr.set_txmode("IDLE")
    best, run, cur = None, [], []
    for row in r.rows:
        if row[2] and row[3] == 0:
            cur.append(row[0])
            if len(cur) > len(run):
                run = list(cur)
        else:
            cur = []
    if run:
        best = run[len(run) // 2]
        r.derive("eye_taps", [run[0], run[-1]])
        r.derive("eye_width_ps", len(run) * 78.125)
        r.derive("centre_tap", best)
    else:
        bers = [(row[4] if row[4] is not None else 1.0, row[0]) for row in r.rows]
        best = min(bers)[1] if bers else None
        r.note("no error-free tap; best tap by BER")
        r.derive("centre_tap", best)
    if apply and best is not None:
        cdr.set_idly(best)
        s.cal.set("cdr.idly_centre", best, "D9")
    else:
        cdr.set_idly(idly0)
    return r

"""afebench.cross - cross-block tests on one all-in-one board (SOFTWARE_PLAN.md 3.7)

Each test changes the block through Session.block() (guided switch, or FW-1 later).
Settings stay in a block while it is deselected, so the TX keeps sending with
repeat while the switches select RX or CDR.

  X-1 loopback        TX HS packets -> line -> RX capture, decode, compare; per TX_AMP;
                      TAP_S optimisation
  X-2 squelch_matrix  TX amplitude steps x V_SQ sweep -> trip map, scale factor;
                      disconnect part with the termination off
  X-3 tx_rx_cdr       TX HS packets -> RX loop -> CDR: RXPKT, SYNC bits lost
  X-4 pll_cdr         PLL locked -> CDR coarse = external: calibration, tracking
"""
from . import sweeps

# nominal line level of the HS driver: I = 17.78 mA x code / 1200 into the terminations
I_PER_CODE_MA = 17.78 / 1200


def nominal_hs_mV(code, loads=1):
    """single-ended HS level for `loads` 45-ohm terminations in parallel"""
    return I_PER_CODE_MA * code * 45.0 / loads


def _tx_running(s, pattern="TEST_PACKET", gap=256, amp=None, term=True):
    tx = s.block("TX")
    tx.set(CTRL={"DRV_DIS": 0, "SYNC_DIS": 0}, TERM={"HS_TERM_EN": int(term), "DP_PULLUP_EN": 0})
    if amp is not None:
        tx.set_amp(amp)
    tx.start(pattern, "HS", rpt=True, gap=gap)
    return tx


def loopback(s, amps=(8,), taps=range(0, 16), pre=64, tap_sweep=True):
    """X-1: TX Test_Packet loop with HS_TERM_EN; RX capture on squelch, decode, compare
    (t_on / t_off) per TX_AMP; then the TAP_S sweep"""
    r = s.new_result("X-1", "TX -> line -> RX loopback", settings=dict(amps=list(amps)),
                     columns=["tx_amp", "packets", "matched", "bit_errors", "crc_errors", "t_on_ns", "t_off_ns",
                              "odd_fraction"])
    tx = _tx_running(s)
    amp0 = tx.get("TRIM_TX")
    sub = []
    for a in amps:
        s.block("TX").set_amp(a)
        c = sweeps.rx_capture_decode(s, pre=pre, expect="test_packet", save_capture=True)
        sub.append(c)
        d = c.derived
        r.add(a, d["packets"], d.get("matched"), d.get("bit_errors"), d["crc_errors"] or 0,
              round(d["t_on_ns"]["mean"], 2) if "t_on_ns" in d else None,
              round(d["t_off_ns"]["mean"], 2) if "t_off_ns" in d else None,
              d.get("interleave", {}).get("odd_fraction"))
    if tap_sweep:
        t = sweeps.rx_tap_sweep(s, taps=taps, pre=pre)
        sub.append(t)
        r.derive("best_tap_s", t.derived.get("best_tap_s"))
    tx = s.block("TX")
    tx.set_amp(amp0)
    tx.stop()
    crc = sum(row[4] for row in r.rows)
    r.derive("crc_errors", crc)
    r.judge("rx.capture.crc_errors", crc if any(row[1] for row in r.rows) else None)
    r.sub = sub
    return r


def squelch_matrix(s, codes=(150, 187, 225), vsq=(800, 2600, 25), dwell=0.05, disc=True,
                   vdisc=(800, 2400, 25), apply=False):
    """X-2: TX DAC override codes (expert range: low amplitudes) x V_SQ sweep -> trip
    per amplitude, mean scale factor (calibration DB); with disc: the termination
    off (about 800 mV, no far-end load) and a V_DISC sweep"""
    r = s.new_result("X-2", "squelch / disconnect calibration matrix",
                     settings=dict(codes=list(codes), vsq=list(vsq), vdisc=list(vdisc), dwell=dwell),
                     columns=["kind", "tx_dac_code", "amplitude_mV", "trip_code", "ratio"])
    tx = _tx_running(s)
    ratios = []
    for code in codes:
        tx = s.block("TX")
        tx.dac_override(code)
        tx.set(TERM={"HS_TERM_EN": 1})
        amp = s.op.measure("line.hs_amplitude", "HS amplitude at the RX input, TX DAC code %d" % code, "mV")
        if amp is None:
            amp = nominal_hs_mV(code)
            r.note("code %d: nominal amplitude %.0f mV used (no measurement)" % (code, amp))
        sw = sweeps.squelch_sweep(s, *vsq, dwell=dwell, amplitude_mV=amp)
        tc, ratio = sw.derived.get("trip_code_mV"), sw.derived.get("ratio")
        r.add("squelch", code, round(amp, 1), tc, ratio)
        if ratio:
            ratios.append(ratio)
    if ratios:
        k = sum(ratios) / len(ratios)
        r.derive("sq_ratio", k)
        r.derive("sq_ratio_spread", max(ratios) - min(ratios))
        rx = s.block("RX")
        code_now = rx.get("DAC_SQ")
        s.cal.set("rx.sq_ratio", k, "X-2")
        r.judge("rx.squelch.trip", k * code_now, "squelch trip at V_SQ = %d" % code_now)
        if apply:
            rx.write("DAC_SQ", int(round(125 / k)), verify=True)
            s.cal.set("rx.v_sq_code", int(round(125 / k)), "X-2")
    if disc:
        tx = s.block("TX")
        tx.dac_override(None)
        tx.set(TERM={"HS_TERM_EN": 1})
        amp = s.op.measure("line.hs_amplitude", "HS amplitude at the RX input, one termination", "mV")
        if amp is None:
            amp = nominal_hs_mV(tx.amp_code(tx.get("TRIM_TX")))
        sw = sweeps.disc_sweep(s, *vdisc, dwell=dwell, amplitude_mV=amp)
        tc, ratio = sw.derived.get("trip_code_mV"), sw.derived.get("ratio")
        r.add("disconnect", None, round(amp, 1), tc, ratio)
        if ratio:
            r.derive("dc_ratio", ratio)
            rx = s.block("RX")
            r.judge("rx.disc.trip", ratio * rx.get("DAC_DC"), "disconnect trip at V_DISC = %d" % rx.get("DAC_DC"))
    tx = s.block("TX")
    tx.dac_override(None)
    tx.stop()
    return r


def tx_rx_cdr(s, duration=1.0, gap=256):
    """X-3: TX HS Test_Packets on the line, CDR data source = RX loop (EP57 D2):
    CDR RXPKT against the TX packet rate, SYNC bits lost.  RXOK is not used: the
    CDR checker expects its own payload."""
    r = s.new_result("X-3", "TX -> RX -> CDR", settings=dict(duration=duration, gap=gap))
    tx = _tx_running(s, gap=gap)
    v = tx.read("CTRL", "PATTERN", "LEN", "GAP")
    period = sweeps.tx_cycle_s(v["PATTERN"] & 7, (v["CTRL"] >> 2) & 3, v["LEN"], v["GAP"])
    cdr = s.block("CDR")
    ctrl0 = cdr.get("CTRL")
    cdr.set_txmode("IDLE")
    cdr.enable(True)
    cdr.set_data_source("rx")
    s.clock.sleep(0.05)
    cdr.clear()
    t0 = s.clock.now()
    s.clock.sleep(duration)
    k = cdr.counters(wait=False)
    dt = s.clock.now() - t0
    expected = dt / period
    n = max(k["rxpkt"], 1)
    r.derive("tx_period_us", period * 1e6)
    r.derive("expected_packets", round(expected))
    r.derive("rxpkt", k["rxpkt"])
    r.derive("rx_ratio", k["rxpkt"] / expected if expected else None)
    r.derive("lost_mean", k["losts"] / n)
    r.derive("lostmax", k["lostmax"])
    r.derive("lostmin", k["lostmin"])
    r.derive("clk_rx_ppm", cdr.ppm())
    if not k["rxpkt"]:
        r.note("no packets received: CDR not locked to the line?")
    elif abs(k["rxpkt"] / expected - 1) > 0.02:
        r.note("RXPKT differs from the TX rate by more than 2 % (the PC's time base is not exact)")
    r.judge("cdr.packets.sync_lost", k["lostmax"] if k["rxpkt"] else None)
    cdr.write("CTRL", cdr.rb.reg("CTRL").rmw_base(ctrl0))
    s.block("TX").stop()
    return r


def pll_cdr(s, refs=("24M", "19M2"), vtune_steps_mV=(-200, 0, 200)):
    """X-4: PLL locked at 480 MHz, CDR coarse = external (CDR_CH_OUT_PLL): D5
    calibration, then the CDR frequency per PLL reference and per open-loop
    VTUNE step (tracking slope)"""
    r = s.new_result("X-4", "PLL -> CDR coarse", settings=dict(refs=list(refs), vtune_steps=list(vtune_steps_mV)),
                     columns=["case", "pll_locked", "vtune_V", "cdr_f_hz", "cdr_ppm"])
    sel = {"24M": ("OSC_24M", "REF_24M"), "19M2": ("OSC_19M2", "REF_19M2")}
    pll = s.block("PLL")
    pctrl0, prefsel0, pdac0 = pll.get("CTRL"), pll.get("REFSEL"), pll.get("DAC")
    pll.set(CTRL={"PLL_EN": 1, "OPEN_LOOP": 0, "REFSRC": "OSC_24M"})
    pll.set_refsel("REF_24M")
    s.clock.sleep(0.01)
    cdr = s.block("CDR")
    cctrl0 = cdr.get("CTRL")
    cdr.set_coarse_source("ext")
    cal = sweeps.cdr_freq_cal(s)
    r.derive("va_mV", cal.derived.get("va_mV"))
    r.judge("cdr.cal.ppm", cal.derived.get("ppm"), "CLK_RX after D5 with the PLL as coarse source")
    for ref in refs:
        pll = s.block("PLL")
        src, rs = sel[ref]
        pll.set(CTRL={"REFSRC": src, "OPEN_LOOP": 0})
        pll.set_refsel(rs)
        s.clock.sleep(0.01)
        st, vt = pll.status(), pll.vtune_v()
        cdr = s.block("CDR")
        f = cdr.freq_hz()
        r.add("ref " + ref, st["PLL_LOCK"], round(vt, 3), round(f, 1), round((f / 480e6 - 1) * 1e6, 1))
    v480 = None
    pts = []
    for d in vtune_steps_mV:
        pll = s.block("PLL")
        if v480 is None:
            pll.set(CTRL={"REFSRC": "OSC_24M", "OPEN_LOOP": 0})
            pll.set_refsel("REF_24M")
            s.clock.sleep(0.01)
            v480 = pll.vtune_v()
        pll.set_open_loop(True, dac_mv=int(round(v480 * 1000 + d)))
        s.clock.sleep(0.005)
        vt = pll.vtune_v()
        cdr = s.block("CDR")
        f = cdr.freq_hz()
        pts.append((vt, f))
        r.add("vtune %+d mV" % d, 0, round(vt, 3), round(f, 1), round((f / 480e6 - 1) * 1e6, 1))
    if len(pts) >= 2:
        k, _ = sweeps.linfit([p[0] for p in pts], [p[1] for p in pts])
        r.derive("tracking_MHz_per_V", k / 1e6)
    pll = s.block("PLL")
    pll.write("DAC", pdac0)
    pll.write("REFSEL", prefsel0)
    pll.write("CTRL", pll.rb.reg("CTRL").rmw_base(pctrl0))
    cdr = s.block("CDR")
    cdr.write("CTRL", cdr.rb.reg("CTRL").rmw_base(cctrl0))
    return r

"""afebench.cable - two boards on a USB-C cable (SOFTWARE_PLAN.md 3.8, Y1-Y9)

Every test takes the Bench and the transmitting role `tx` ("A" or "B"); the other
board receives.  Y9 (run_all / report) runs each test in both directions.  The TX
interlock (bench.Bench) is active throughout: every TX start first idles the other
board's TX.  The result goes into the receiving board's session (its role and serial
in the result) with the direction in the settings and the title.

  Y1 hs_capture     HS packets tx -> rx capture, decode, compare, TAP_S sweep; next to
                    the receiving board's own loop (X-1)
  Y2 hs_cdr         HS packets tx -> rx CDR (data source RX loop): RXPKT, SYNC bits lost,
                    CLK_RX against 480 MHz, per GAP
  Y3 squelch_far    tx DAC override steps x rx V_SQ sweep -> far-end trip map, cable loss
  Y4 term_matrix    both HS terminations in all four combinations: rx SQ / DC counts,
                    tx's own DC count (host-side disconnect), against the expected trips
  Y5 attach         rx as device (DP pull-up / 1.5 k D- on the fixture), tx as host:
                    line state SE0 -> J -> SE0 read through tx's TX STATUS, attach time
  Y6 fs_packets     FS / LS user packets tx -> rx capture (RX_OUT edge), FS / LS decode
  Y7 chirp          rx = device sends chirp K; tx = host captures it (DISC_RISE)
  Y8 soak           Y2 over a long time, per interval
  Y9 run_all/report every test in both directions, one report
"""
import datetime
import json
import math
import os

from . import cross, rxdecode, sweeps, usb

DIRS = {"A": "A->B", "B": "B->A"}


def _pair(bench, tx):
    tx = tx.upper()
    return bench[tx], bench[bench.other(tx)], DIRS[tx]


def _result(srx, func, title, d, **kw):
    r = srx.new_result(func, "%s, %s" % (title, d), **kw)
    r.settings["direction"] = d
    return r


def _hs_source(s, pattern="TEST_PACKET", gap=256, length=None, user=None, term=True, amp=None):
    """HS packets with repeat from session s (the interlock idles the other TX)"""
    tx = s.block("TX")
    tx.set(CTRL={"DRV_DIS": 0, "SYNC_DIS": 0}, TERM={"HS_TERM_EN": int(term), "DP_PULLUP_EN": 0})
    if user is not None:
        tx.load_buffer(user)
        length = len(user)
    if amp is not None:
        tx.set_amp(amp)
    tx.start(pattern, "HS", rpt=True, gap=gap, length=length)
    return tx


def _listener(s, term=True, fs_rx=False):
    """receiving board: TX idle (interlock state), its HS termination on / off"""
    tx = s.block("TX")
    tx.idle()
    tx.set(TERM={"HS_TERM_EN": int(term), "DP_PULLUP_EN": 0, "FS_RX_EN": int(fs_rx)})


def _expect(pattern, length=None, user=None):
    if pattern == "TEST_PACKET":
        return "test_packet"
    if pattern == "PRBS7":
        return "prbs7:%d" % length
    return [user]


# ====================================================================== Y1
def hs_capture(bench, tx="A", patterns=("TEST_PACKET", "PRBS7", "USER"), prbs_len=48, user=None,
               taps=range(0, 16), near_end=True, gap=256):
    """Y1: tx sends HS packets (both terminations on); rx captures on the squelch,
    decodes and compares; TAP_S sweep; optionally the same on rx's own loop (X-1)"""
    stx, srx, d = _pair(bench, tx)
    user = user or usb.data("DATA1", bytes(range(1, 21)))
    r = _result(srx, "Y1", "HS capture over the cable", d,
                settings=dict(patterns=list(patterns), prbs_len=prbs_len, near_end=near_end),
                columns=["pattern", "packets", "matched", "bit_errors", "crc_errors", "t_on_ns", "t_off_ns",
                         "odd_fraction"])
    _listener(srx, term=True)
    sub, bit_err, crc = [], 0, 0
    for p in patterns:
        n = prbs_len if p == "PRBS7" else None
        _hs_source(stx, p, gap=gap, length=n, user=user if p == "USER" else None)
        if p == "USER":
            srx.driver("TX").calib["user_buffer"] = user          # expected packet for the compare
        c = sweeps.rx_capture_decode(srx, expect=_expect(p, n, user), save_capture=True)
        sub.append(c)
        dd = c.derived
        r.add(p, dd["packets"], dd.get("matched"), dd.get("bit_errors"), dd["crc_errors"] or 0,
              round(dd["t_on_ns"]["mean"], 2) if "t_on_ns" in dd else None,
              round(dd["t_off_ns"]["mean"], 2) if "t_off_ns" in dd else None,
              dd.get("interleave", {}).get("odd_fraction"))
        bit_err += dd.get("bit_errors") or 0
        crc += dd["crc_errors"] or 0
    _hs_source(stx, "TEST_PACKET", gap=gap)
    t = sweeps.rx_tap_sweep(srx, taps=taps)
    sub.append(t)
    r.derive("best_tap_s_far", t.derived.get("best_tap_s"))
    got = any(row[1] for row in r.rows)
    r.derive("bit_errors", bit_err)
    r.judge("rx.capture.crc_errors", crc if got else None)
    r.judge("cable.bit_errors", bit_err if got else None)
    if near_end:
        x1 = cross.loopback(srx, amps=(8,), taps=taps)            # the interlock idles stx's TX
        sub.append(x1)
        r.derive("best_tap_s_near", x1.derived.get("best_tap_s"))
        near = x1.rows[0] if x1.rows else None
        if near:
            r.add("X-1 own loop", near[1], near[2], near[3], near[4], near[5], near[6], near[7])
    bench.all_idle()
    r.sub = sub
    return r


# ====================================================================== Y2 / Y8
def _cdr_on_line(srx):
    cdr = srx.block("CDR")
    ctrl0 = cdr.get("CTRL")
    cdr.set_txmode("IDLE")
    cdr.enable(True)
    cdr.set_data_source("rx")
    return cdr, ctrl0


def hs_cdr(bench, tx="A", gaps=(256, 64, 15), duration=10.0):
    """Y2: tx HS Test_Packets per GAP; rx's CDR on the RX loop: RXPKT against the TX
    packet rate, SYNC bits lost, CLK_RX against 480 MHz (= tx's bit rate seen with
    rx's 60 MHz: both oscillators)"""
    stx, srx, d = _pair(bench, tx)
    r = _result(srx, "Y2", "HS CDR over the cable", d, settings=dict(gaps=list(gaps), duration=duration),
                columns=["gap", "tx_period_us", "expected", "rxpkt", "rx_ratio", "lost_mean", "lostmax", "lostmin",
                         "clk_rx_ppm"])
    _listener(srx, term=True)
    lost, ppms = [], []
    cdr, ctrl0 = None, None
    for g in gaps:
        tx = _hs_source(stx, gap=g)
        v = tx.read("CTRL", "PATTERN", "LEN", "GAP")
        period = sweeps.tx_cycle_s(v["PATTERN"] & 7, (v["CTRL"] >> 2) & 3, v["LEN"], v["GAP"])
        if cdr is None:
            cdr, ctrl0 = _cdr_on_line(srx)
        cdr = srx.block("CDR")
        srx.clock.sleep(0.05)
        cdr.clear()
        t0 = srx.clock.now()
        srx.clock.sleep(duration)
        k = cdr.counters(wait=False)
        dt = srx.clock.now() - t0
        exp = dt / period
        n = max(k["rxpkt"], 1)
        ppm = cdr.ppm() if k["rxpkt"] else None
        r.add(g, round(period * 1e6, 4), round(exp), k["rxpkt"], round(k["rxpkt"] / exp, 4) if exp else None,
              round(k["losts"] / n, 2), k["lostmax"], k["lostmin"], round(ppm, 1) if ppm is not None else None)
        if k["rxpkt"]:
            lost.append(k["lostmax"])
            ppms.append(ppm)
    srx.block("CDR").write("CTRL", cdr.rb.reg("CTRL").rmw_base(ctrl0))
    bench.all_idle()
    if not lost:
        r.note("no packets received: is rx's CDR locked to the line (D5 calibration)?")
    r.derive("lostmax", max(lost) if lost else None)
    r.derive("clk_rx_ppm", sweeps.stats(ppms) if ppms else None)
    r.judge("cdr.packets.sync_lost", max(lost) if lost else None)
    r.judge("usb.hs.rate_ppm", max(ppms, key=abs) if ppms else None, "CLK_RX locked to the far TX")
    return r


def soak(bench, tx="A", duration=3600.0, interval=60.0, gap=64):
    """Y8: Y2 for a long time, one row per interval (counts per interval); both
    boards' CLK_RX / PLL only at the start and the end (each needs a guided switch)"""
    stx, srx, d = _pair(bench, tx)
    r = _result(srx, "Y8", "long-run soak", d, settings=dict(duration=duration, interval=interval, gap=gap),
                columns=["t_s", "rxpkt", "rx_ratio", "lost_mean", "lostmax", "clk_rx_ppm"])
    ends = {}
    for when in ("start",):
        ends[when] = _clock_snapshot(bench)
    _listener(srx, term=True)
    tx = _hs_source(stx, gap=gap)
    v = tx.read("CTRL", "PATTERN", "LEN", "GAP")
    period = sweeps.tx_cycle_s(v["PATTERN"] & 7, (v["CTRL"] >> 2) & 3, v["LEN"], v["GAP"])
    cdr, ctrl0 = _cdr_on_line(srx)
    srx.clock.sleep(0.05)
    cdr.clear()
    t0 = srx.clock.now()
    prev = dict(rxpkt=0, losts=0)
    t_prev = t0
    worst = 0
    while srx.clock.now() - t0 < duration:
        srx.clock.sleep(min(interval, duration - (srx.clock.now() - t0)))
        k = cdr.counters(wait=False)
        now = srx.clock.now()
        n = (k["rxpkt"] - prev["rxpkt"]) & 0xFFFFFF
        ls = (k["losts"] - prev["losts"]) & 0xFFFFFF
        exp = (now - t_prev) / period
        r.add(round(now - t0, 1), n, round(n / exp, 4) if exp else None, round(ls / max(n, 1), 2), k["lostmax"],
              round(cdr.ppm(), 1) if n else None)
        worst = max(worst, k["lostmax"])
        prev, t_prev = k, now
    srx.block("CDR").write("CTRL", cdr.rb.reg("CTRL").rmw_base(ctrl0))
    bench.all_idle()
    ends["end"] = _clock_snapshot(bench)
    r.derive("clocks", ends)
    silent = sum(1 for row in r.rows if not row[1])
    r.derive("silent_intervals", silent)
    if silent:
        r.note("%d interval(s) without packets" % silent)
    r.judge("cdr.packets.sync_lost", worst if len(r.rows) > silent else None)
    return r


def _clock_snapshot(bench):
    """PLL f_bit of both boards (guided switches to PLL)"""
    out = {}
    for role in bench.ROLES:
        pll = bench[role].block("PLL")
        out[role] = dict(pll_lock=pll.status().get("PLL_LOCK"), pll_f_bit=round(pll.f_bit(wait=True), 1))
    return out


# ====================================================================== Y3
def squelch_far(bench, tx="A", codes=(300, 375, 450), vsq=(800, 2600, 25), dwell=0.05, calibrate=True):
    """Y3: tx's DAC override steps; rx sweeps V_SQ (X9) at each -> far-end trip per
    amplitude (codes about twice X-2's: two terminations halve the level).  With rx's near-end calibration (rx.sq_ratio from X-2) the far-end
    amplitude follows, and from it the cable loss against the nominal level
    (both terminations, 45 ohm each).  calibrate: run X-2 on rx first when it has no
    calibration (rx's own TX: the interlock idles tx meanwhile)"""
    stx, srx, d = _pair(bench, tx)
    r = _result(srx, "Y3", "squelch trip at the far end", d,
                settings=dict(codes=list(codes), vsq=list(vsq), dwell=dwell),
                columns=["tx_dac_code", "nominal_mV", "measured_mV", "trip_code", "far_mV", "loss_db"])
    near = None
    if calibrate and not srx.cal.get("rx.sq_ratio"):
        stx.block("TX").set(TERM={"HS_TERM_EN": 0})              # X-2 assumes one termination
        near = cross.squelch_matrix(srx, vsq=vsq, dwell=dwell, disc=False)
        r.sub = [near]
        r.derive("near_end_ratio", near.derived.get("sq_ratio"))
    _listener(srx, term=True)
    _hs_source(stx)
    cal = srx.cal.get("rx.sq_ratio")
    if not cal:
        r.note("no squelch calibration of board %s (X-2): the far-end level and the cable loss "
               "need it; trip codes only" % srx.role)
    losses = []
    for code in codes:
        t = stx.block("TX")
        t.dac_override(code)
        nominal = cross.nominal_hs_mV(code, loads=2)
        meas = srx.measure("line.hs_amplitude",
                              "HS amplitude at board %s's input, TX DAC code %d on board %s" % (srx.role, code, stx.role),
                              "mV")
        old = srx.cal.get("rx.sq_ratio")
        x9 = sweeps.squelch_sweep(srx, vsq[0], vsq[1], vsq[2], dwell=dwell, amplitude_mV=None if meas is None else meas)
        if old is not None:
            srx.cal.set("rx.sq_ratio", old, "Y3 (kept)")          # the far-end ratio is not a calibration
            srx.driver("RX").calib["sq_ratio"] = old
        trip = x9.derived.get("trip_code_mV")
        far = cal * trip if (cal and trip) else None
        loss = 20 * math.log10(nominal / far) if far else None
        if loss is not None:
            losses.append(loss)
        r.add(code, round(nominal, 1), meas, trip, round(far, 1) if far else None,
              round(loss, 2) if loss is not None else None)
    stx.block("TX").dac_override(None)
    bench.all_idle()
    if losses:
        mean = sum(losses) / len(losses)
        r.derive("loss_db", round(mean, 2))
        bench.cable["loss_db"] = round(mean, 2)
        r.judge("cable.loss_db", round(mean, 2))
    else:
        r.judge("cable.loss_db", None)
    return r


# ====================================================================== Y4
def term_matrix(bench, tx="A", dwell=0.1, margin=0.1):
    """Y4: tx sends HS packets; HS_TERM_EN of tx / rx in all four combinations.
    rx counts SQ / DC, tx's own RX counts DC (host disconnect detection).  Expected
    from the nominal level (I x parallel 45 ohm; unterminated about 1 V) and the trips
    (calibration or nominal ratio x DAC code); within `margin` of a trip: not judged"""
    stx, srx, d = _pair(bench, tx)
    r = _result(srx, "Y4", "termination matrix", d, settings=dict(dwell=dwell, margin=margin),
                columns=["term_tx", "term_rx", "level_mV", "rx_sq", "rx_dc", "tx_dc", "expect_rx_sq", "expect_rx_dc",
                         "expect_tx_dc", "match"])
    loss = bench.cable.get("loss_db") or 0.0
    t = _hs_source(stx)
    code = _dac_code(t)
    trips = {}
    for s in (stx, srx):
        rx = s.block("RX")
        rx.set(CTRL={"RX_EN": 1})
        trips[s.role] = rx.trips_mv()
    mism = 0
    for tt in (1, 0):
        for tr in (1, 0):
            stx.block("TX").set(TERM={"HS_TERM_EN": tt})
            srx.block("TX").set(TERM={"HS_TERM_EN": tr})
            loads = tt + tr
            near = cross.nominal_hs_mV(code, loads) if loads else 1000.0
            far = near * 10 ** (-loss / 20)
            n_rx = _count(srx, dwell)
            n_tx = _count(stx, dwell)

            def exp(level, trip):
                if abs(level - trip) < margin * trip:
                    return None
                return level > trip
            e = (exp(far, trips[srx.role][0]), exp(far, trips[srx.role][1]), exp(near, trips[stx.role][1]))
            got = (n_rx[0] > 0, n_rx[1] > 0, n_tx[1] > 0)
            ok = all(x is None or x == y for x, y in zip(e, got))
            mism += 0 if ok else 1
            r.add(tt, tr, round(near, 1), n_rx[0], n_rx[1], n_tx[1], e[0], e[1], e[2], ok)
    stx.block("TX").set(TERM={"HS_TERM_EN": 1})
    bench.all_idle()
    srx.block("TX").set(TERM={"HS_TERM_EN": 1})
    r.derive("mismatches", mism)
    r.derive("dac_code", code)
    r.judge("cable.term_mismatch", mism)
    return r


def _dac_code(tx):
    v = tx.read("TRIM_TX", "DAC")
    return v["DAC"] & 0xFFF if v["DAC"] & 0x8000 else tx.amp_code(v["TRIM_TX"] & 0xF)


def _count(s, dwell):
    rx = s.block("RX")
    c0 = rx.counters()
    s.clock.sleep(dwell)
    c1 = rx.counters()
    return rx.delta16(c1[0], c0[0]), rx.delta16(c1[1], c0[1])


# ====================================================================== Y5
def attach(bench, tx="A", ls=True, polls=50, poll_s=0.002):
    """Y5: board tx = host (PD_EN0 / PD_EN1, FS_RX_EN), board rx = device.  The host
    reads RXDP / RXDM / RXRCV: SE0 detached, FS J after the device's DP pull-up,
    SE0 again after it is off; with ls: LS J (D- high) with the fixture's 1.5 k."""
    stx, srx, d = _pair(bench, tx)
    host, dev = stx, srx
    r = _result(srx, "Y5", "FS / LS attach and line state", d, settings=dict(ls=ls),
                columns=["step", "expect", "rxdp", "rxdm", "rxrcv", "state", "ok", "ms"])
    bench.all_idle()
    h = host.block("TX")
    h.set(TERM={"DP_PULLUP_EN": 0, "HS_TERM_EN": 0, "PD_EN0": 1, "PD_EN1": 1, "FS_RX_EN": 1})
    dv = dev.block("TX")
    dv.set(TERM={"DP_PULLUP_EN": 0, "HS_TERM_EN": 0, "PD_EN0": 0, "PD_EN1": 0})
    errors, attach_ms = 0, None

    def state(v):
        return {(0, 0): "SE0", (1, 0): "J (FS)", (0, 1): "J (LS)", (1, 1): "SE1"}[(v["RXDP"], v["RXDM"])]

    def check(step, want, wait=False):
        nonlocal errors
        h = host.block("TX")
        t0 = host.clock.now()
        for _ in range(polls if wait else 1):
            v = h.status()
            if state(v) == want:
                break
            host.clock.sleep(poll_s)
        ms = (host.clock.now() - t0) * 1e3
        ok = state(v) == want
        errors += 0 if ok else 1
        r.add(step, want, v["RXDP"], v["RXDM"], v["RXRCV"], state(v), ok, round(ms, 2))
        return ms

    check("detached", "SE0")
    t0 = dev.clock.now()
    dev.block("TX").set(TERM={"DP_PULLUP_EN": 1})
    t_write = dev.clock.now()
    check("DP pull-up on (FS attach)", "J (FS)", wait=True)
    attach_ms = (host.clock.now() - t0) * 1e3
    r.derive("write_ms", round((t_write - t0) * 1e3, 2))
    dev.block("TX").set(TERM={"DP_PULLUP_EN": 0})
    check("DP pull-up off (detach)", "SE0", wait=True)
    if ls:
        if host.op.confirm("Fit the 1.5 k D- pull-up (D- to 3.3 V) on the fixture at board %s" % dev.role):
            check("1.5 k D- pull-up (LS attach)", "J (LS)", wait=True)
            host.op.confirm("Remove the 1.5 k D- pull-up from the fixture at board %s" % dev.role)
            check("D- pull-up removed", "SE0", wait=True)
        else:
            r.note("LS attach skipped by the operator")
    host.block("TX").set(TERM={"PD_EN0": 0, "PD_EN1": 0})
    r.derive("errors", errors)
    r.derive("attach_ms", round(attach_ms, 2))
    r.judge("cable.line_state_errors", errors)
    r.judge("cable.attach_ms", round(attach_ms, 2), "PC side: write to the device, polls of the host")
    return r


# ====================================================================== Y6
def fs_packets(bench, tx="A", speed="FS", packet=None, gap=6000):
    """Y6: tx sends a user packet at FS / LS with repeat; rx captures it on an RX_OUT
    edge and decodes it with the FS / LS decoder; rx's TX STATUS shows the static levels"""
    stx, srx, d = _pair(bench, tx)
    pkt = packet or usb.data("DATA0", bytes([0x80, 0x06, 0x00, 0x01, 0x00, 0x00, 0x12, 0x00]))
    r = _result(srx, "Y6", "%s packets over the cable" % speed, d,
                settings=dict(speed=speed, packet=pkt.hex(), gap=gap),
                columns=["t_ns", "pid", "status", "n_bytes", "match", "rate_mbps"])
    _listener(srx, term=False, fs_rx=True)
    t = stx.block("TX")
    t.set(CTRL={"DRV_DIS": 0, "SYNC_DIS": 0}, TERM={"HS_TERM_EN": 0, "DP_PULLUP_EN": 0, "FS_RX_EN": 1})
    t.load_buffer(pkt)
    t.start("USER", speed, rpt=True, length=len(pkt), gap=gap)
    srx.driver("TX").calib["user_buffer"] = pkt
    c = sweeps.rx_capture_decode(srx, trig="RX_OUT_EDGE", expect=[pkt], speed=speed)
    for row in c.rows:
        r.add(row[0], row[1], row[2], row[3], row[6], None)
    rates = c.derived.get("rate_mbps")
    nominal = {"FS": 12.0, "LS": 1.5}[speed]
    ppm = (rates["mean"] / nominal - 1) * 1e6 if rates else None
    st = srx.block("TX").status()
    r.derive("rx_static", dict(RXDP=st["RXDP"], RXDM=st["RXDM"], RXRCV=st["RXRCV"]))
    r.derive("packets", c.derived["packets"])
    r.derive("matched", c.derived.get("matched"))
    r.derive("bit_errors", c.derived.get("bit_errors"))
    r.derive("rate_ppm", round(ppm, 1) if ppm is not None else None)
    got = bool(c.derived["packets"])
    r.judge("rx.capture.crc_errors", c.derived["crc_errors"] if got else None)
    r.judge("cable.bit_errors", c.derived.get("bit_errors") if got else None)
    r.judge("usb.%s.rate_ppm" % speed.lower(), round(ppm, 1) if ppm is not None else None,
            "bit rate from the RX_OUT edges (rx's capture clock)")
    if not got:
        r.note("no %s packets decoded" % speed)
    for n in c.notes:
        r.note(n)
    bench.all_idle()
    r.sub = [c]
    return r


# ====================================================================== Y7
def chirp(bench, tx="A", pre=64, timeout=2.0):
    """Y7: board tx = host (termination on: the host's 45 ohm), board rx = device sends
    chirp K (pull-up on, termination off, 1 ms).  The host captures on DISC_RISE: the
    K level from the trigger to the buffer end (a lower bound of the duration), its
    DC count; the level by a scope reading.  The host's K-J answer needs FW-8."""
    stx, srx, d = _pair(bench, tx)
    host, dev = stx, srx
    r = _result(host, "Y7", "device chirp", d, settings=dict(pre=pre),
                columns=["quantity", "value", "unit"])
    bench.all_idle()
    host.block("TX").set(TERM={"HS_TERM_EN": 1, "DP_PULLUP_EN": 0, "FS_RX_EN": 1})
    rx = host.block("RX")
    rx.set(CTRL={"RX_EN": 1})
    c0 = rx.counters()
    rx.arm("DISC_RISE", pre)
    dev.block("TX").preset("chirp_k")
    rx = host.block("RX")
    if not rx.wait_done(timeout):
        r.note("no DISC_RISE trigger at board %s within %.1f s" % (host.role, timeout))
        r.judge("cable.chirp_k_us", None)
        r.judge("usb.hs.vchirpk", None)
        bench.all_idle()
        return r
    aw = rx.get("AW")
    meta = {"tap_m": rx.get("TAP_M"), "tap_s": rx.get("TAP_S")}
    words = host.link.dump(0, 1 << aw, verify=False, block=rx.rb)
    c1 = rx.counters()
    x, _, dc = rxdecode.streams(words, slave_first=meta["tap_s"] >= meta["tap_m"])
    k0 = next((i for i in range(1, len(x)) if x[i - 1] == 1 and x[i] == 0), None)
    k1 = next((i for i in range(k0 or 0, len(x)) if x[i] == 1), None) if k0 is not None else None
    if k0 is None:
        r.note("no K in the capture")
        dur, bound = None, ""
    else:
        end = k1 if k1 is not None else len(x)
        dur = (end - k0) * rxdecode.SAMPLE_NS / 1e3
        bound = "" if k1 is not None else " (still K at the buffer end: lower bound)"
    r.add("chirp K seen" + bound, round(dur, 2) if dur is not None else None, "us")
    r.add("DC_CNT at the host", rx.delta16(c1[1], c0[1]), "events")
    r.add("DISC_A high in the capture", round(sum(dc) * rxdecode.SQ_NS / 1e3 / 2, 2), "us")
    lvl = host.measure("usb.hs.vchirpk", "chirp K level at board %s (scope, differential)" % host.role, "mV")
    r.add("chirp K level", lvl, "mV")
    r.derive("chirp_k_us", round(dur, 2) if dur is not None else None)
    r.judge("cable.chirp_k_us", round(dur, 2) if dur is not None else None, "lower bound: buffer")
    r.judge("usb.hs.vchirpk", lvl)
    bench.all_idle()
    host.block("TX").set(TERM={"FS_RX_EN": 0})
    return r


# ====================================================================== Y9
TESTS = {
    "Y1": (hs_capture, "HS capture over the cable"),
    "Y2": (hs_cdr, "HS CDR over the cable"),
    "Y3": (squelch_far, "squelch trip at the far end"),
    "Y4": (term_matrix, "termination matrix"),
    "Y5": (attach, "FS / LS attach and line state"),
    "Y6": (fs_packets, "FS / LS packets"),
    "Y7": (chirp, "device chirp"),
    "Y8": (soak, "long-run soak"),
}

QUICK = {"Y1": dict(taps=range(3, 10)), "Y2": dict(duration=1.0), "Y8": dict(duration=60.0, interval=10.0)}


def run_all(bench, tests=("Y1", "Y2", "Y3", "Y4", "Y5", "Y6", "Y7"), directions=("A", "B"), params=None,
            progress=None):
    """Y9: every test in both directions -> list of (test id, tx role, Result)"""
    out = []
    params = params or {}
    try:
        for tid in tests:
            for tx in directions:
                if progress:
                    progress(tid, DIRS[tx])
                fn = TESTS[tid][0]
                res = fn(bench, tx=tx, **params.get(tid, {}))
                res.path = bench[bench.other(tx) if tid != "Y7" else tx].finish(res)
                out.append((tid, tx, res))
    finally:
        bench.all_idle()
    return out


def report(bench, runs, outdir):
    """Y9: one JSON report covering both boards, the cable and every test / direction;
    returns (path, text summary).  The HTML report follows in S6."""
    order = {"pass": 0, "info": 0, "skipped": 0, "marginal": 1, "fail": 2}
    tests = []
    worst = "pass"
    for tid, tx, res in runs:
        v = res.verdict
        tests.append(dict(test=tid, title=TESTS[tid][1], direction=DIRS[tx], verdict=v, board=res.board,
                          derived=res.derived, verdicts=res.verdicts, notes=res.notes,
                          file=getattr(res, "path", None)))
        if order.get(v, 0) > order.get(worst, 0):
            worst = v
    boards = {role: dict(serial=s.serial, port=getattr(s.link.t, "name", None)) for role, s in bench.s.items()}
    rep = dict(kind="two-board report (Y9)", created=datetime.datetime.now().isoformat(timespec="seconds"),
               boards=boards, cable=bench.cable, verdict=worst, tests=tests,
               interlock_events=[dict(t=round(t, 4), role=r, action=a) for t, r, a in bench.events])
    path = None
    if outdir:
        os.makedirs(outdir, exist_ok=True)
        stamp = datetime.datetime.now().strftime("%Y%m%d_%H%M%S")
        path = os.path.join(outdir, "Y9_%s_%s_%s.json" % (boards["A"]["serial"], boards["B"]["serial"], stamp))
        from .results import _jsonable
        with open(path, "w") as f:
            json.dump(_jsonable(rep), f, indent=1)
    lines = ["Two-board report: A = %s, B = %s, cable %s%s: %s" % (
        boards["A"]["serial"], boards["B"]["serial"], bench.cable.get("name") or "?",
        ", %.2f dB" % bench.cable["loss_db"] if bench.cable.get("loss_db") is not None else "", worst)]
    for t in tests:
        bad = [v["key"] for v in t["verdicts"] if v["verdict"] in ("fail", "marginal")]
        lines.append("  %-3s %-30s %-5s %-8s %s" % (t["test"], t["title"], t["direction"], t["verdict"],
                                                  ", ".join(bad)))
    return path, "\n".join(lines)

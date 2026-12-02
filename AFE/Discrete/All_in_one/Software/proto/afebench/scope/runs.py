"""afebench.scope.runs - automated scope runs (E7) and comparisons (E8)

    s: Session, scope: driver.IScope.  Every run starts the TX itself, restores the
    registers it changed and stops the TX, also after an error.  In two-board setups the
    TX interlock applies as everywhere (TxDriver.start).
"""
import contextlib

from ..results import Result
from ..sweeps import linfit
from . import fsls, hs

TARGET_MV = 400.0


@contextlib.contextmanager
def _hs_tx(s, *keep):
    """Test_Packet with repeat; registers `keep` and TERM restored and the TX stopped at the end"""
    tx = s.block("TX")
    old = {k: tx.get(k) for k in ("TERM",) + keep}
    try:
        tx.preset("hs_test_packet")
        yield tx
    finally:
        tx = s.block("TX")
        tx.stop()
        for k, v in old.items():
            tx.write(k, v, verify=True)


def _take(s, scope, n, settle):
    s.clock.sleep(settle)
    return [scope.acquire() for _ in range(n)]


def _point(wfs, scope, template):
    """(measurements, mask test) of one operating point, or None"""
    k = hs.load_factor(scope.load_ohm) if scope.load_ohm else 1.0
    pks = [p for w in wfs for p in hs.packets(w.scaled(k))]
    return (hs.measure(pks), hs.mask_test(pks, template), pks) if pks else None


def _notes(r, scope):
    i = r.columns.index("mask_hits")
    if any(row[i] for row in r.rows):
        r.note("mask_hits counts points inside the mask and beyond the peak lines; " + hs.PEAK_NOTE)
    if scope.bandwidth is None or scope.bandwidth < 2.5e9:
        r.note("scope bandwidth %s: edges and mask results are indicative (2.5 GHz recommended)"
               % ("not given" if scope.bandwidth is None else "%.2g GHz" % (scope.bandwidth / 1e9)))
    if scope.load_ohm:
        r.note("levels corrected from the %g ohm scope inputs to a 45 ohm load; the receiving board's HS_TERM_EN "
               "must be off" % scope.load_ohm)


COLS = ["v_j_mV", "eye_height_mV", "rise_ps", "fall_ps", "jitter_pp_ps", "mask_hits", "mask_margin_pct"]


def _cols(p):
    if p is None:
        return [None] * len(COLS)
    m, k, _ = p
    return [1e3 * m["v_j"], 1e3 * m["eye_height"], None if m["rise"] is None else 1e12 * m["rise"],
            None if m["fall"] is None else 1e12 * m["fall"], 1e12 * m["jitter_pp"], k["hits"] + k["peak_hits"],
            k["margin_pct"]]


def eye(s, scope, acquisitions=8, template=1, settle=0.01):
    """HS eye of this board's TX at its present settings -> (Result E5, packets)"""
    scope.setup("HS")
    with _hs_tx(s):
        wfs = _take(s, scope, acquisitions, settle)
    r, pks = hs.analyse(wfs, template, scope.load_ohm, scope.bandwidth, limits=s.limits, board=s.board_label)
    r.settings.update(scope.settings())
    s.results.append(r)
    return r, pks


def amp_sweep(s, scope, amps=tuple(range(16)), acquisitions=2, template=1, settle=0.05):
    """eye per TX_AMP; the code nearest 400 mV, mV per DAC code (calibration DB, as T8)"""
    r = s.new_result("E7A", "HS eye per TX_AMP", block="TX", columns=["tx_amp", "dac_code"] + COLS,
                     settings=dict(scope.settings(), amps=list(amps), acquisitions=acquisitions, template=str(template)))
    scope.setup("HS")
    with _hs_tx(s, "TRIM_TX", "DAC") as tx:
        tx.dac_override(None)
        for a in amps:
            tx.set_amp(a)
            p = _point(_take(s, scope, acquisitions, settle), scope, template)
            r.add(a, tx.amp_code(a), *_cols(p))
    ok = [row for row in r.rows if row[2] is not None]
    if ok:
        best = min(ok, key=lambda row: abs(row[2] - TARGET_MV))
        r.derive("best_tx_amp", best[0])
        r.derive("best_v_j_mV", best[2])
        r.judge("usb.hs.vhsoh", best[2], "J level at the best TX_AMP")
        r.judge("usb.hs.mask_hits", best[7], "mask hits at the best TX_AMP")
    else:
        r.judge("usb.hs.vhsoh", float("nan"))
    if len(ok) >= 2:
        k, b = linfit([row[1] for row in ok], [row[2] for row in ok])
        r.derive("amp_mV_per_code", k)
        r.derive("amp_offset_mV", b)
        s.cal.set("tx.amp_mV_per_code", k, "E7A")
    _notes(r, scope)
    return r


def lead_lag_sweep(s, scope, leads=(0, 2, 4, 6, 8, 10, 16), lags=(0, 2, 4), acquisitions=1, template=1, settle=0.01):
    """packet frame per TX_LEAD (J before the SYNC) and TX_LAG (last level held after the EOP)"""
    r = s.new_result("E7L", "HS packet per TX_LEAD / TX_LAG", block="TX",
                     columns=["tx_lead", "tx_lag", "lead_bits", "eop_bits"] + COLS,
                     settings=dict(scope.settings(), leads=list(leads), lags=list(lags), acquisitions=acquisitions,
                                   template=str(template)))
    scope.setup("HS")
    with _hs_tx(s, "TRIM_LEAD") as tx:
        for le in leads:
            for la in lags:
                tx.set(verify=True, TRIM_LEAD={"TX_LEAD": le, "TX_LAG": la})
                p = _point(_take(s, scope, acquisitions, settle), scope, template)
                r.add(le, la, *((None, None) if p is None else (p[0]["lead_bits"], p[0]["eop_bits"])), *_cols(p))
    hits = [row[9] for row in r.rows]
    r.judge("usb.hs.mask_hits", float("nan") if None in hits else max(hits), "worst mask hits of the sweep")
    _notes(r, scope)
    return r


def term_sweep(bench, scope, tx="A", acquisitions=2, template=1, settle=0.01):
    """eye with HS_TERM_EN of both boards in all four combinations (Y4); the scope needs a
    high-impedance probe on the live line"""
    if scope.load_ohm:
        raise ValueError("term_sweep needs a high-impedance probe: scope inputs of %g ohm would load the link"
                         % scope.load_ohm)
    stx, srx = bench[tx], bench[bench.other(tx)]
    r = stx.new_result("E7T", "HS eye per termination combination", block="TX", columns=["term_tx", "term_rx"] + COLS,
                       settings=dict(scope.settings(), tx=tx, acquisitions=acquisitions, template=str(template)))
    scope.setup("HS")
    rx_old = srx.block("TX").get("TERM")
    try:
        with _hs_tx(stx):
            for tt in (1, 0):
                for tr in (1, 0):
                    srx.block("TX").set(TERM={"HS_TERM_EN": tr})
                    stx.block("TX").set(TERM={"HS_TERM_EN": tt})
                    r.add(tt, tr, *_cols(_point(_take(stx, scope, acquisitions, settle), scope, template)))
    finally:
        srx.block("TX").write("TERM", rx_old, verify=True)
    r.judge("usb.hs.vhsoh", r.rows[0][2] if r.rows[0][2] is not None else float("nan"), "J level, both terminations on")
    r.judge("usb.hs.mask_hits", r.rows[0][7] if r.rows[0][7] is not None else float("nan"),
            "mask hits, both terminations on")
    _notes(r, scope)
    return r


def fsls_run(s, scope, speed="FS", settle=0.01):
    """E6 on the running TX (preset fs_user / ls_user)"""
    scope.setup(speed)
    tx = s.block("TX")
    old = tx.get("TERM")
    try:
        tx.preset(speed.lower() + "_user")
        s.clock.sleep(settle)
        wf = scope.acquire()
    finally:
        tx.stop()
        tx.write("TERM", old, verify=True)
    r = fsls.analyse(wf, speed, limits=s.limits, board=s.board_label)
    r.settings.update(scope.settings())
    s.results.append(r)
    return r


# ---------------------------------------------------------------- E8
def compare(eyes, template=1, digital=None):
    """E8: eyes = [(name, packets)], the first is the reference (simulation, board A); digital:
    result of rxdecode.digital_eye (X12), its jitter is shown next to them"""
    r = Result("E8", "eye comparison", settings=dict(template=str(template), reference=eyes[0][0]),
               columns=["eye", "bits"] + COLS + ["jitter_rms_ps"])
    for name, pks in eyes:
        if not pks:
            r.add(name, 0, *_cols(None), None)
            r.note("%s: no HS packet" % name)
            continue
        m = hs.measure(pks)
        r.add(name, m["bits"], *_cols((m, hs.mask_test(pks, template), pks)), 1e12 * m["jitter_rms"])
    ref = r.rows[0]
    for row in r.rows[1:]:
        if ref[2] is not None and row[2] is not None:
            r.derive("delta " + row[0], {c: row[i] - ref[i] for i, c in enumerate(r.columns)
                                         if i >= 2 and c != "mask_hits" and None not in (row[i], ref[i])})
    if digital:
        r.add("digital eye (X12)", digital["edges"], None, None, None, None, digital["pp_ps"], None, None, digital["rms_ps"])
        r.note("the digital eye has no levels, and its 0.52 ns sample grid is part of its jitter")
    return r

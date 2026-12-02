"""afebench.scope.fsls - FS / LS measurements on D+ and D- (E6)

As Transmitter/sim/run_fsls.py: matching = mean rise / mean fall time, VCRS = voltage where
the wires cross, the first transition from idle and transitions next to SE0 excluded.
Different: 10-90 % refers to the settled levels of each wire (the script uses one low level
for both; the pull-up lifts D+ by 83 mV, which makes its fall times about 4 % longer).
"""
import numpy as np

from ..results import Result
from .waveform import crossings, edges, upsample

TB = {"FS": 1 / 12e6, "LS": 1 / 1.5e6}


def measure(wf, speed, dp=None, dm=None):
    """dict of values in SI units, or None when no packet is found"""
    tb = TB[speed]
    p, m = wf.pair(dp, dm)
    k = max(1, int(np.ceil(wf.dt / 2e-9)))
    p, m = upsample(p, k), upsample(m, k)
    dt = wf.dt / k
    t = wf.t0 + dt * np.arange(len(p))
    top = np.maximum(p, m)
    e = edges(t, p - m, 1.0)
    # bursts: more than 8 bit times without an edge end a packet
    groups, g = [], []
    for x in e:
        if g and x[0] - g[-1][0] > 8.5 * tb:
            groups.append(g)
            g = []
        g.append(x)
    groups.append(g)
    groups = [g for g in groups if len(g) >= 6]
    if not groups:
        return None

    def se0(x):                                 # both wires low on the way: not a J/K transition
        return float(top[x[2]:x[3] + 1].min()) < 0.8

    hi, lo = ([], []), ([], [])                 # settled levels of (D+, D-): a pull-up lifts one wire only
    for g in groups:
        for a, b in zip(g, g[1:]):
            if b[0] - a[0] > 1.5 * tb and not se0(b):
                i = int((b[0] - 0.3 * tb - t[0]) / dt)
                j = int(m[i] > p[i])            # the wire that is high
                hi[j].append((p, m)[j][i])
                lo[1 - j].append((m, p)[j][i])
    if not any(hi) or not any(lo):
        return None
    # a short packet may have long runs in one state only: then the other wire's level
    vh, vl = ([float(np.median(x[i] or x[1 - i])) for i in (0, 1)] for x in (hi, lo))
    voh, vol = min(vh), max(vl)
    lev = [(vl[i] + 0.1 * (vh[i] - vl[i]), vl[i] + 0.9 * (vh[i] - vl[i])) for i in (0, 1)]
    mid = 0.5 * (voh + vol)
    tr, tf, vcrs, tie, ppm = [], [], [], [], []
    for g in groups:
        ok = [x for x in g[1:] if not se0(x)]
        n = np.concatenate([[0], np.cumsum(np.maximum(1, np.rint(np.diff([x[0] for x in ok]) / tb)))])
        if len(ok) >= 4:
            s, c = np.polyfit(n, [x[0] for x in ok], 1)
            tie += list(np.array([x[0] for x in ok]) - (c + s * n))
            ppm.append(1e6 * (tb / s - 1))
        for x in g[1:]:
            if se0(x):
                continue
            w = slice(max(0, int((x[0] - 0.5 * tb - t[0]) / dt)), int((x[0] + 0.5 * tb - t[0]) / dt) + 1)
            u, d = (0, 1) if x[1] else (1, 0)
            ra, rb = (crossings(t[w], (p, m)[u][w], v, True) for v in lev[u])
            fa, fb = (crossings(t[w], (p, m)[d][w], v, False) for v in lev[d])
            if len(ra) and len(rb) and len(fa) and len(fb):
                tr.append(rb[0] - ra[0])
                tf.append(fa[0] - fb[0])
                vcrs.append(float(np.interp(x[0], t, p)))
    if not tr:
        return None
    dn, up = crossings(t, top, mid, False), crossings(t, top, mid, True)
    width = []
    for x in dn:
        u = up[up > x]
        if len(u) and 0.5 * tb < u[0] - x < 4 * tb:
            width.append(float(u[0] - x))
    return dict(packets=len(groups), edges=len(tr), voh=voh, vol=vol, tr=float(np.mean(tr)), tf=float(np.mean(tf)),
                match=100 * float(np.mean(tr) / np.mean(tf)), vcrs=(min(vcrs), float(np.mean(vcrs)), max(vcrs)),
                jitter_pp=float(np.ptp(tie)) if tie else None, rate_ppm=float(np.mean(ppm)) if ppm else None,
                se0=float(np.mean(width)) if width else None)


def analyse(wf, speed="FS", limits=None, board=None, **channels):
    r = Result("E6", "%s edges, crossover, EOP" % speed, block="TX", board=board, limits=limits,
               settings=dict(speed=speed, file=wf.meta.get("file"), dt_ps=1e12 * wf.dt))
    m = measure(wf, speed, **channels)
    s = speed.lower()
    if m is None:
        r.note("no %s packet found" % speed)
        r.judge("usb.fsls.vcrs", float("nan"))
        return r
    for key, name, f in (("packets", "packets", 1), ("edges", "edges", 1), ("voh", "voh_V", 1), ("vol", "vol_V", 1),
                         ("jitter_pp", "jitter_pp_ns", 1e9), ("se0", "se0_ns", 1e9)):
        r.derive(name, None if m[key] is None else m[key] * f)
    r.derive("vcrs_mean_V", m["vcrs"][1])
    x = "usb.fs.tf" if speed == "FS" else "usb.ls.tl"
    r.judge(x + "r", 1e9 * m["tr"])
    r.judge(x + "f", 1e9 * m["tf"])
    r.judge(x + "rfm", m["match"])
    r.judge("usb.fsls.vcrs", m["vcrs"][0], label="lowest crossover voltage")
    r.judge("usb.fsls.vcrs", m["vcrs"][2], label="highest crossover voltage")
    r.judge("tx.fsls.vcrs", m["vcrs"][1])
    r.judge("usb.%s.rate_ppm" % s, m["rate_ppm"])
    return r

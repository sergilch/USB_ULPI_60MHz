"""afebench.scope.hs - HS eye, mask test and measurements (E3, E4, E5)

Clock recovery per packet: every differential zero crossing gets its bit number from the
distance to the previous one, then a straight line through (bit number, time) gives the
bit period and phase.  The residuals are the TIE.  No loop filter: slow wander inside one
packet shows up as jitter, rate offsets do not.

Eye axis: 0 and 1 UI are the mean crossings, 0.5 UI the centre.  The eye covers the bits
between the first and the last edge of a packet (the rest of the EOP and the turn-off are
not part of it).
"""
import json
import os

import numpy as np

from .. import rxdecode, usb
from ..results import Result
from .waveform import crossings, edges, upsample

UI = 1 / 480e6
PTS = 64                        # interpolated points per UI (at least)
HYST = 0.1                      # V differential: below the smallest receiver eye
MASKS = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "..", "shared",
                                      "scope", "usb_hs_masks.json"))


def masks(path=MASKS):
    with open(path, encoding="utf-8") as f:
        return json.load(f)["templates"]


def load_factor(load_ohm, near_ohm=45.0, nominal_ohm=45.0):
    """correction of the level of the HS current source (near-end termination near_ohm) read
    on scope inputs of load_ohm to the level on the nominal far-end termination"""
    def par(a, b):
        return a * b / (a + b)
    return par(near_ohm, nominal_ohm) / par(near_ohm, load_ohm)


PEAK_NOTE = "peak-line hits: the lower peak level (475 mV, UI without a transition) is not confirmed against USB 2.0 7.1.2.2"


class Packet:
    """one HS packet: interpolated waveform, edges, recovered clock, line bits (J = 1)"""

    def __init__(self, t, d, cm, e):
        self.t, self.d, self.cm = t, d, cm
        self.et = np.array([x[0] for x in e])
        self.rising = np.array([x[1] for x in e])
        self.n = np.concatenate([[0], np.cumsum(np.maximum(1, np.rint(np.diff(self.et) / UI)))]).astype(int)
        self.ui, self.t0 = np.polyfit(self.n, self.et, 1)
        self.tie = self.et - (self.t0 + self.ui * self.n)
        # bit k lies between crossing numbers k and k + 1
        run = np.diff(np.append(self.n, self.n[-1] + 8))
        self.bits = [int(r) for r, c in zip(self.rising, run) for _ in range(c)]
        self.nbits = int(self.n[-1])            # bits inside the eye

    def centre(self):
        return np.interp(self.t0 + self.ui * (np.arange(self.nbits) + 0.5), self.t, self.d)

    def decode(self):
        """(bytes or None, status)"""
        data, st = rxdecode.decode_line(self.bits)
        if not data:
            return None, st
        return bytes(data), usb.check(bytes(data)) if st == "ok" else st


def packets(wf, dp=None, dm=None, diff=None, min_edges=16):
    """HS packets of a waveform.  Two channels (D+, D-), or diff=<channel> of a differential
    probe (then there is no common mode)"""
    if diff is not None or len(wf.ch) == 1:
        d0, cm0 = wf.ch[diff or next(iter(wf.ch))], None
    else:
        p, m = wf.pair(dp, dm)
        d0, cm0 = p - m, (p + m) / 2
    k = max(1, int(np.ceil(UI / PTS / wf.dt)))
    # coarse search on the raw samples, then interpolation of the packet only
    raw = edges(wf.t, d0, HYST, 1.5 * UI)
    groups, g = [], []
    for e in raw:
        if g and e[0] - g[-1][0] > 12 * UI:
            groups.append(g)
            g = []
        g.append(e)
    groups.append(g)
    out = []
    for g in groups:
        if len(g) < min_edges:
            continue
        a = max(0, g[0][2] - int(40 * UI / wf.dt))       # TX_LEAD up to 31 bits
        b = min(len(wf), g[-1][3] + int(16 * UI / wf.dt) + 2)
        t = wf.t0 + wf.dt * (a + np.arange((b - a) * k) / k)
        d = upsample(d0[a:b], k)
        e = edges(t, d, HYST, 1.5 * UI)
        if len(e) >= min_edges:
            out.append(Packet(t, d, None if cm0 is None else upsample(cm0[a:b], k), e))
    return out


# ---------------------------------------------------------------- mask
def gauge(x, v, hexagon):
    """scale of the mask (about 0.5 UI, 0 V) at which each point lies on its border:
    < 1 = inside the mask = hit"""
    h = np.array([[p[0] - 0.5, p[1] * 1e-3] for p in hexagon])
    x = np.asarray(x) - 0.5
    g = np.full(len(x), -np.inf)
    for (x1, y1), (x2, y2) in zip(h, np.roll(h, -1, axis=0)):
        nx, ny = y2 - y1, x1 - x2               # normal of the side
        c = nx * x1 + ny * y1
        g = np.maximum(g, (nx * x + ny * np.asarray(v)) / c)
    return g


def eye_points(pk):
    """(x in UI 0..1, volts, bit follows a transition) of every eye point of a packet"""
    grid = (np.arange(PTS) + 0.5) / PTS
    n = np.repeat(np.arange(pk.nbits), PTS)
    x = np.tile(grid, pk.nbits)
    v = np.interp(pk.t0 + pk.ui * (n + x), pk.t, pk.d)
    first = np.zeros(pk.nbits, bool)
    first[pk.n[:-1]] = True
    return x, v, first[n]


def mask_test(pks, template):
    m = masks()[str(template)]
    best, hits, bits_hit, peaks, total = np.inf, 0, 0, 0, 0
    for pk in pks:
        x, v, first = eye_points(pk)
        g = gauge(x, v, m["hexagon"])
        best = min(best, float(g.min()))
        hits += int((g < 1).sum())
        bits_hit += int((g < 1).reshape(-1, PTS).any(axis=1).sum())
        lim = np.where(first, m["peak_mV"][0], m["peak_mV"][1]) * 1e-3
        peaks += int((np.abs(v) > lim).sum())
        total += len(v)
    return dict(template=str(template), hits=hits, bits_hit=bits_hit, peak_hits=peaks, points=total,
                margin_pct=100 * (best - 1), confirmed=m["confirmed"])


def density(pks, nx=128, ny=160, vmax=0.6):
    """2-UI eye density (rows: volts from -vmax, columns: -0.5 .. 1.5 UI)"""
    h = np.zeros((ny, nx))
    xb, yb = np.linspace(-0.5, 1.5, nx + 1), np.linspace(-vmax, vmax, ny + 1)
    for pk in pks:
        if pk.nbits < 3:
            continue
        n = np.arange(1, pk.nbits - 1)
        x = np.linspace(-0.5, 1.5, 2 * nx, endpoint=False) + 0.5 / nx
        v = np.interp((pk.t0 + pk.ui * (n[:, None] + x[None, :])).ravel(), pk.t, pk.d)
        h += np.histogram2d(v, np.tile(x, len(n)), bins=(yb, xb))[0]
    return h


# ---------------------------------------------------------------- measurements
def _edge_times(pk, vj, vk):
    """10-90 % times of the edges with at least two equal bits on both sides"""
    r, f = [], []
    gap = np.diff(pk.n)
    for i in range(1, len(pk.n) - 1):
        if gap[i - 1] < 2 or gap[i] < 2:
            continue
        s = (pk.t > pk.et[i] - pk.ui) & (pk.t < pk.et[i] + pk.ui)
        up = bool(pk.rising[i])
        a = crossings(pk.t[s], pk.d[s], vk + 0.1 * (vj - vk), up)
        b = crossings(pk.t[s], pk.d[s], vk + 0.9 * (vj - vk), up)
        if len(a) and len(b):
            (r if up else f).append(abs(b[0] - a[0]))
    return r, f


def measure(pks):
    """dict of the E5 values over all packets (SI units)"""
    hi, lo, tie, rise, fall, cm, eop, lead = [], [], [], [], [], [], [], []
    for pk in pks:
        c = pk.centre()
        b = np.array(pk.bits[:pk.nbits])
        hi.append(c[b == 1])
        lo.append(c[b == 0])
        tie.append(pk.tie)
    hi, lo, tie = np.concatenate(hi), np.concatenate(lo), np.concatenate(tie)
    vj, vk = float(np.median(hi)), float(np.median(lo))
    for pk in pks:
        r, f = _edge_times(pk, vj, vk)
        rise += r
        fall += f
        if pk.cm is not None:
            cm.append(np.interp(pk.et, pk.t, pk.cm))
        half = 0.5 * (vj if pk.rising[-1] else -vk)
        tail = (pk.t > pk.et[-1] + pk.ui) & (np.abs(pk.d) < half)
        if tail.any():
            eop.append((pk.t[tail][0] - pk.et[-1]) / pk.ui)
        # J before the first J -> K edge (TX_LEAD); a first edge K -> J belongs to the SYNC: no lead
        off = (pk.t < pk.et[0] - 0.5 * pk.ui) & (pk.d < 0.5 * vj)
        if pk.rising[0]:
            lead.append(0.0)
        elif off.any():
            lead.append((pk.et[0] - pk.t[off][-1]) / pk.ui)
    ui = float(np.mean([pk.ui for pk in pks]))
    pp = float(tie.max() - tie.min())
    return dict(packets=len(pks), bits=int(sum(pk.nbits for pk in pks)), rate_ppm=1e6 * (UI / ui - 1), v_j=vj, v_k=vk,
                eye_height=float(hi.min() - lo.max()), eye_width=ui - pp, jitter_pp=pp, jitter_rms=float(tie.std()),
                rise=float(np.mean(rise)) if rise else None, fall=float(np.mean(fall)) if fall else None,
                edges=len(rise) + len(fall), v_cross_cm=float(np.mean(np.concatenate(cm))) if cm else None,
                eop_bits=float(np.mean(eop)) if eop else None,
                lead_bits=float(np.mean(lead)) if lead else None, tie=tie)


def analyse(wfs, template=1, load_ohm=None, bandwidth=None, limits=None, board=None, **channels):
    """E3-E5 of one or more acquisitions -> (Result, packets).  load_ohm: scope input
    resistance per wire when the scope is the far-end termination; bandwidth: Hz (SR15)"""
    k = load_factor(load_ohm) if load_ohm else 1.0
    pks = [p for w in wfs for p in packets(w.scaled(k) if k != 1 else w, **channels)]
    r = Result("E5", "HS eye and measurements", block="TX", board=board, limits=limits,
               settings=dict(template=str(template), load_ohm=load_ohm, load_factor=k, bandwidth_Hz=bandwidth,
                             files=[w.meta.get("file") for w in wfs], dt_ps=[1e12 * w.dt for w in wfs]),
               columns=["packet", "bits", "rate_ppm", "jitter_pp_ps", "content"])
    if not pks:
        r.note("no HS packet found (differential edges beyond +-%.0f mV)" % (1e3 * HYST))
        r.judge("usb.hs.mask_hits", float("nan"))
        return r, pks
    for i, p in enumerate(pks):
        r.add(i, p.nbits, 1e6 * (UI / p.ui - 1), 1e12 * float(np.ptp(p.tie)), p.decode()[1])
    m = measure(pks)
    for key, name, f in (("packets", "packets", 1), ("bits", "bits", 1), ("v_j", "v_j_mV", 1e3), ("v_k", "v_k_mV", 1e3),
                         ("eye_height", "eye_height_mV", 1e3), ("eye_width", "eye_width_ps", 1e12),
                         ("jitter_pp", "jitter_pp_ps", 1e12), ("jitter_rms", "jitter_rms_ps", 1e12),
                         ("v_cross_cm", "v_cross_cm_mV", 1e3), ("eop_bits", "eop_bits", 1),
                         ("lead_bits", "lead_bits", 1)):
        r.derive(name, None if m[key] is None else m[key] * f)
    mt = mask_test(pks, template)
    for key in ("points", "bits_hit", "peak_hits", "margin_pct"):
        r.derive("mask_" + key, mt[key])
    h, b = np.histogram(m["tie"] * 1e12, bins=32)
    r.derive("tie_hist", dict(counts=h.tolist(), edges_ps=b.tolist()))
    r.judge("usb.hs.mask_hits", mt["hits"] + mt["peak_hits"])
    r.judge("usb.hs.rate_ppm", m["rate_ppm"])
    r.judge("usb.hs.thsr", None if m["rise"] is None else 1e12 * m["rise"])
    r.judge("usb.hs.thsf", None if m["fall"] is None else 1e12 * m["fall"])
    if mt["confirmed"] is None:
        r.note("template %s: mask numbers not confirmed against the USB 2.0 specification" % template)
    if mt["peak_hits"] and mt["confirmed"] is not None:
        r.note(PEAK_NOTE)
    if bandwidth is None:
        r.note("scope bandwidth not given: results below 2.5 GHz are indicative only")
    elif bandwidth < 2.5e9:
        r.note("scope bandwidth %.2g GHz < 2.5 GHz: edges read too slow, eye and mask results are indicative"
               % (bandwidth / 1e9))
    slow = [w for w in wfs if w.dt > 200.1e-12]
    if slow:
        r.note("sample rate below 5 GS/s: the interpolation between samples is unreliable")
    return r, pks

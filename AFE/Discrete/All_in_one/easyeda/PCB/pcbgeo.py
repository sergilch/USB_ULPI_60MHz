#!/usr/bin/env python3
"""pcbgeo.py - exact copper geometry of an EasyEDA Std PCB JSON (ZedBoard mm).

Shared by check_pcb.py (clearance check) and round_corners.py (arc fillets).

Copper items, per copper layer ("1" Top ... "2" Bottom, "21"-"24" inner):
  segment  (L, net, a, b, half_width, owner)  tracks, arc chords, vias (a == b)
  pad      (L, net, shape, name)              shape ("poly", pts) or ("cap", a, b, r)
Unplated holes count as pads of net "<hole>" on every layer.  Arcs (ARC~ on a
copper layer) are split into chords of at most ARC_STEP degrees.
"""
import math
import re

K = 0.254                                   # mm per EasyEDA unit
OX, OY = 4000.0, 3600.0
CU = ("1", "2", "21", "22", "23", "24")
ARC_STEP = 7.5                              # degrees per chord
B = 2.0                                     # mm, bucket size


def zb(x, y):
    return ((float(x) - OX) * K, (OY - float(y)) * K)


def nums(s):
    return [float(t) for t in re.findall(r"-?\d+(?:\.\d+)?(?:e-?\d+)?", s)]


# ------------------------------------------------------------------- distances
def sd(p, a, b):
    dx, dy = b[0] - a[0], b[1] - a[1]
    l2 = dx * dx + dy * dy
    t = 0 if l2 == 0 else max(0, min(1, ((p[0] - a[0]) * dx + (p[1] - a[1]) * dy) / l2))
    return math.hypot(p[0] - a[0] - t * dx, p[1] - a[1] - t * dy)


def cross(a, b, c, e):
    def o(p, q, r):
        return (q[0] - p[0]) * (r[1] - p[1]) - (q[1] - p[1]) * (r[0] - p[0])
    return o(a, b, c) * o(a, b, e) < 0 and o(c, e, a) * o(c, e, b) < 0


def ss(a, b, c, e):
    """distance between segments a-b and c-e."""
    return 0 if cross(a, b, c, e) else min(sd(a, c, e), sd(b, c, e), sd(c, a, b), sd(e, a, b))


def inside(p, poly):
    c = False
    for i in range(len(poly)):
        (x1, y1), (x2, y2) = poly[i], poly[(i + 1) % len(poly)]
        if (y1 > p[1]) != (y2 > p[1]) and p[0] < (x2 - x1) * (p[1] - y1) / (y2 - y1) + x1:
            c = not c
    return c


def seg_pad_gap(a, b, h, shp):
    """edge gap between a segment (half width h) and a pad shape."""
    if shp[0] == "cap":
        return ss(a, b, shp[1], shp[2]) - shp[3] - h
    pl = shp[1]
    if inside(a, pl) or inside(b, pl):
        return -1.0
    return min(ss(a, b, pl[k], pl[(k + 1) % len(pl)]) for k in range(len(pl))) - h


# ------------------------------------------------------------------- arcs
def arc_geom(path):
    """'M x1 y1 A rx ry rot large sweep x2 y2' (canvas units) -> centre, radius,
    start / end angle (rad, mm frame), signed sweep (rad), all in mm."""
    v = nums(path)
    (x1, y1), r, large, sweep, (x2, y2) = zb(v[0], v[1]), v[2] * K, int(v[5]), int(v[6]), zb(v[7], v[8])
    # EasyEDA Std draws (and DRC-checks) sweep-flag 0 as counter-clockwise in the
    # mm frame (y up); checked against its DRC distances of arc / pad pairs
    ccw = sweep == 0
    mx, my = (x1 + x2) / 2, (y1 + y2) / 2
    dx, dy = x2 - x1, y2 - y1
    q = math.hypot(dx, dy)
    r = max(r, q / 2)
    hgt = math.sqrt(max(r * r - q * q / 4, 0))
    ux, uy = -dy / q, dx / q                  # left normal of the chord
    s = 1 if (ccw != bool(large)) else -1     # centre on the left for a small ccw arc
    cx, cy = mx + s * hgt * ux, my + s * hgt * uy
    a1 = math.atan2(y1 - cy, x1 - cx)
    a2 = math.atan2(y2 - cy, x2 - cx)
    sw = a2 - a1
    if ccw and sw <= 0:
        sw += 2 * math.pi
    if not ccw and sw >= 0:
        sw -= 2 * math.pi
    return (cx, cy), r, a1, sw


def arc_points(path):
    (cx, cy), r, a1, sw = arc_geom(path)
    n = max(1, int(math.ceil(abs(math.degrees(sw)) / ARC_STEP)))
    return [(cx + r * math.cos(a1 + sw * k / n), cy + r * math.sin(a1 + sw * k / n))
            for k in range(n + 1)]


# ------------------------------------------------------------------- parsing
def pad_shape(g):
    if g[10].strip() and g[1] in ("RECT", "POLYGON"):
        v = nums(g[10])
        return ("poly", [zb(v[i], v[i + 1]) for i in range(0, len(v) - 1, 2)])
    x, y = zb(g[2], g[3])                     # OVAL / ELLIPSE: capsule along the long side
    w, h = float(g[4]) * K, float(g[5]) * K
    a = math.radians(-float(g[11] or 0))
    r, l = min(w, h) / 2, (max(w, h) - min(w, h)) / 2
    ux, uy = (math.cos(a), math.sin(a)) if w >= h else (-math.sin(a), math.cos(a))
    return ("cap", (x - l * ux, y - l * uy), (x + l * ux, y + l * uy), r)


def parse(doc):
    """-> segs, pads (see module docstring); segment owner = gId of its shape."""
    segs, pads = [], []
    for s in doc["shape"]:
        f = s.split("~")
        if f[0] == "TRACK" and f[2] in CU:
            v = nums(f[4])
            pts = [zb(v[i], v[i + 1]) for i in range(0, len(v) - 1, 2)]
            for a, b in zip(pts, pts[1:]):
                segs.append((f[2], f[3], a, b, float(f[1]) * K / 2, f[5]))
        elif f[0] == "ARC" and f[2] in CU and f[3]:
            pts = arc_points(f[4])
            for a, b in zip(pts, pts[1:]):
                segs.append((f[2], f[3], a, b, float(f[1]) * K / 2, f[6]))
        elif f[0] == "VIA":
            p = zb(f[1], f[2])
            for L in CU:                       # through via
                segs.append((L, f[4], p, p, float(f[3]) * K / 2, f[6]))
        sub = s.split("#@$")
        ref = ""
        for t in sub:
            if t.startswith("TEXT~P"):
                ref = t.split("~")[10]
        for t in sub:
            g = t.split("~")
            if g[0] == "HOLE":                 # unplated hole: an obstacle on every layer
                x, y = zb(g[1], g[2])
                for L in CU:
                    pads.append((L, "<hole>", ("cap", (x, y), (x, y), float(g[3]) * K),
                                 "%s hole" % (ref or g[4])))
            elif g[0] == "PAD":
                lay = CU if g[6] == "11" else (g[6],)
                shp = pad_shape(g)
                for L in lay:
                    pads.append((L, g[7], shp, "%s.%s" % (ref, g[8])))
    return segs, pads


def shape_box(shp):
    if shp[0] == "cap":
        return shp[1], shp[2], shp[3]
    xs = [q[0] for q in shp[1]]
    ys = [q[1] for q in shp[1]]
    return (min(xs), min(ys)), (max(xs), max(ys)), 0


def keys(L, a, b, h):
    x0, x1 = min(a[0], b[0]) - h - 0.3, max(a[0], b[0]) + h + 0.3
    y0, y1 = min(a[1], b[1]) - h - 0.3, max(a[1], b[1]) + h + 0.3
    return [(L, i, j) for i in range(int(x0 // B), int(x1 // B) + 1)
            for j in range(int(y0 // B), int(y1 // B) + 1)]


class Copper:
    """bucket index over segments (removable, addable) and pads."""

    def __init__(self, segs, pads):
        self.segs, self.pads = [], pads
        self.alive = []
        self.sbk, self.pbk = {}, {}
        for s in segs:
            self.add(s)
        for k, (L, n, shp, name) in enumerate(pads):
            a, b, r = shape_box(shp)
            for key in keys(L, a, b, r):
                self.pbk.setdefault(key, []).append(k)

    def add(self, s):
        k = len(self.segs)
        self.segs.append(s)
        self.alive.append(True)
        for key in keys(s[0], s[2], s[3], s[4]):
            self.sbk.setdefault(key, []).append(k)
        return k

    def kill(self, owner):
        for k, s in enumerate(self.segs):
            if s[5] == owner:
                self.alive[k] = False

    def gap(self, L, net, a, b, h, skip_owner=None):
        """smallest edge gap from segment a-b (half width h, layer L) to copper of
        other nets (and holes)."""
        g = 1e9
        cs, cp = set(), set()
        for key in keys(L, a, b, h):
            cs.update(self.sbk.get(key, ()))
            cp.update(self.pbk.get(key, ()))
        for j in cs:
            if not self.alive[j]:
                continue
            L2, n2, c, e, h2, ow = self.segs[j]
            if n2 == net or ow == skip_owner:
                continue
            g = min(g, ss(a, b, c, e) - h - h2)
        for j in cp:
            L2, n2, shp, name = self.pads[j]
            if n2 == net:
                continue
            g = min(g, seg_pad_gap(a, b, h, shp))
        return g


# ------------------------------------------------------------------- connectivity
def components(doc, plane_nets={"GND": ("21", "24")}, eps=0.002):
    """connected copper per net: {net: [component, ...]}, component = dict(pads=
    set of pad names, segs=[segment indices into parse()'s segs], plane=bool).
    Copper touches when the edge gap is <= eps.  A track / arc / via is one
    piece across its segments and layers; a THT pad one across its layers; a net
    in plane_nets is joined to its plane by any of its copper on a plane layer
    (vias, THT pads)."""
    segs, pads = parse(doc)
    cu = Copper(segs, pads)
    par = {}

    def find(x):
        while par.setdefault(x, x) != x:
            par[x] = par[par[x]]
            x = par[x]
        return x

    def union(a, b):
        ra, rb = find(a), find(b)
        if ra != rb:
            par[ra] = rb
    first_of = {}
    for k, s in enumerate(segs):
        if not s[1]:
            continue
        find(("s", k))
        o = ("o", s[5])
        union(("s", k), o)
        if s[1] in plane_nets and s[0] in plane_nets[s[1]]:
            union(("s", k), ("plane", s[1]))
    for k, (L, n, shp, name) in enumerate(pads):
        if not n or n == "<hole>":
            continue
        union(("p", k), ("pn", name))             # same pad on several layers
        if n in plane_nets and L in plane_nets[n]:
            union(("p", k), ("plane", n))
    for i, (L, n, a, b, h, ow) in enumerate(segs):
        if not n:
            continue
        cs, cp = set(), set()
        for key in keys(L, a, b, h):
            cs.update(cu.sbk.get(key, ()))
            cp.update(cu.pbk.get(key, ()))
        for j in cs:
            if j > i:
                L2, n2, c, e, h2, ow2 = segs[j]
                if n2 == n and ow2 != ow and ss(a, b, c, e) - h - h2 <= eps:
                    union(("s", i), ("s", j))
        for j in cp:
            L2, n2, shp, name = pads[j]
            if n2 == n and seg_pad_gap(a, b, h, shp) <= eps:
                union(("s", i), ("p", j))
    out = {}
    groups = {}
    for k, (L, n, shp, name) in enumerate(pads):
        if n and n != "<hole>":
            g = groups.setdefault(find(("p", k)), dict(net=n, pads=set(), segs=[], plane=False))
            g["pads"].add(name)
    for k, s in enumerate(segs):
        if s[1]:
            g = groups.setdefault(find(("s", k)), dict(net=s[1], pads=set(), segs=[], plane=False))
            g["segs"].append(k)
    for n in plane_nets:
        r = find(("plane", n))
        if r in groups:
            groups[r]["plane"] = True
    for g in groups.values():
        out.setdefault(g["net"], []).append(g)
    return out, segs, pads


def incomplete(doc):
    """nets whose pads are not all in one connected piece:
    {net: [set of pad names per piece that holds pads]}."""
    comps, segs, pads = components(doc)
    bad = {}
    for n, gs in comps.items():
        withp = [g for g in gs if g["pads"]]
        if len(withp) > 1:
            bad[n] = [g["pads"] for g in withp]
    return bad

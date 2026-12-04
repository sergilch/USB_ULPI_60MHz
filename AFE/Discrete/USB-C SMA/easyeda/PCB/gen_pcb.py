#!/usr/bin/env python3
"""gen_pcb.py - EasyEDA Std PCB of the USB-C plug -> SMA breakout (complete board).

Reads the design of ../gen_schematic.py (parts, nets; footprints from the cached
JLCEDA/EasyEDA Official Library, https://lceda.cn/, https://easyeda.com) and
writes usbc_sma_pcb.json: outline, every footprint placed with its pads on their
nets, every connection routed, GND stitching vias, GND copper areas on all four
layers, silkscreen.  Routing is explicit geometry (no autorouter): the south half
is drawn once and mirrored about the plug's centre line (y = YC) for the north
half, with the net names mapped (MIRROR).  The USB 2.0 pairs are mirror images of
each other and so equal by construction; the SuperSpeed pairs are matched by
45-degree bumps on the shorter line (tune()).

Board: W x H mm, 0.8 mm, 4 layers (see ../../README.md, PCB):
  L1 Top     all high-speed lines (50 ohm microstrip over L2), parts, GND pour
  L2 Inner1  solid GND (reference of L1)
  L3 Inner2  low-speed lines (VBUS, CC, SBU) + GND pour
  L4 Bottom  plug row B stubs, GND pour = the SMA spacer's solder area
Coordinates: mm, origin = board bottom-left, Y up; EasyEDA units (10 mil) with
Y down via E().  Plug J1 on the west edge (rows A top / B bottom, A1 south),
SuperSpeed SMAs on the south and north edges, USB 2.0 SMAs on the east edge.

Every track corner is then rounded (tangent arcs, round_corners.py of the
all-in-one board) and the SuperSpeed bumps re-matched on the rounded lengths.

  python3 gen_pcb.py     -> usbc_sma_pcb.json, placement.csv, lengths.txt
"""
import csv
import json
import math
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(HERE))
import gen_schematic as G  # noqa: E402
sys.path.insert(0, os.path.join(HERE, "..", "..", "..", "All_in_one", "easyeda", "PCB"))
import pcbgeo  # noqa: E402
import round_corners as RC  # noqa: E402   (the all-in-one board's corner rounding)

MM = 1 / 0.254              # EasyEDA unit = 10 mil
OX, OY = 4000.0, 3600.0     # EasyEDA coordinates of the board origin (as pcbgeo.py)

# ----------------------------------------------------------------- board / rules
W, H = 52.0, 54.0
YC = H / 2                  # plug centre line
W_HS = 0.17                 # 50 ohm microstrip, L1 over L2, ~0.1 mm prepreg (estimate: see README)
W_LS = 0.20                 # low-speed (L3)
W_GND = 0.30
VIA_D, VIA_HOLE = 0.50, 0.25
CLR = 0.127                 # DRC clearance
POUR_CLR = {"1": 0.30, "2": 0.25, "21": 0.25, "22": 0.25}
EDGE_SMA = 2.794            # SMA footprint: board edge from its origin (pad 1 centre)
PAD_IN = EDGE_SMA + 2.5     # SMA pad inner end from the edge
SMA_S = {"J5": 8.0, "J4": 18.5, "J2": 29.0, "J3": 39.5}        # south edge, x
SMA_N = {"J7": 8.0, "J6": 18.5, "J8": 29.0, "J9": 39.5}        # north edge, x
SMA_E = {"J13": 10.5, "J10": 21.5, "J11": 32.5, "J12": 43.5}   # east edge, y
MIRROR = {"SSTX1_P": "SSRX2_P", "SSTX1_N": "SSRX2_N", "SSRX1_P": "SSTX2_P", "SSRX1_N": "SSTX2_N",
          "DP1": "DN1", "DP1_SMA": "DN1_SMA", "DN2": "DP2", "DN2_SMA": "DP2_SMA",
          "CC1": "SBU1", "SBU2": "CC2", "VBUS": "VBUS", "GND": "GND"}
PAIRS = [("SSTX1_P", "SSTX1_N"), ("SSRX1_P", "SSRX1_N"), ("SSTX2_P", "SSTX2_N"), ("SSRX2_P", "SSRX2_N"),
         ("DP1", "DN1"), ("DP2", "DN2")]
LAYER = {"top": "1", "bot": "2", "L3": "22"}


def E(x, y):
    return OX + x * MM, OY - y * MM


def f3(v):
    return ("%.4f" % v).rstrip("0").rstrip(".")


_gid = [0]


def gid():
    _gid[0] += 1
    return "gge%d" % _gid[0]


# ----------------------------------------------------------------- footprints
class Xf:
    """footprint-local EasyEDA units (origin = footprint origin, Y down) -> board units"""

    def __init__(self, ox, oy, rot=0):
        self.ox, self.oy, self.rot = ox, oy, rot % 360
        c, s = {0: (1, 0), 90: (0, 1), 180: (-1, 0), 270: (0, -1)}[self.rot]
        self.a, self.b, self.c, self.d = c, -s, s, c

    def p(self, x, y):
        return self.ox + self.a * x + self.b * y, self.oy + self.c * x + self.d * y

    def angle(self, ang):
        return int(round(ang + self.rot)) % 360


def pts(s, xf, ox, oy):
    v = [float(t) for t in s.split()]
    out = []
    for i in range(0, len(v) - 1, 2):
        out += xf.p(v[i] - ox, v[i + 1] - oy)
    return " ".join(f3(t) for t in out)


def path(d, xf, ox, oy):
    tok = re.findall(r"[MLAZmlaz]|-?\d*\.?\d+(?:e-?\d+)?", d)
    out, i, cmd = [], 0, None
    while i < len(tok):
        t = tok[i]
        if t.isalpha():
            cmd = t.upper()
            out.append(cmd)
            i += 1
        elif cmd in ("M", "L"):
            x, y = xf.p(float(tok[i]) - ox, float(tok[i + 1]) - oy)
            out += [f3(x), f3(y)]
            i += 2
        elif cmd == "A":
            x, y = xf.p(float(tok[i + 5]) - ox, float(tok[i + 6]) - oy)
            out += tok[i:i + 5] + [f3(x), f3(y)]
            i += 7
        else:
            raise ValueError("path command %s" % cmd)
    return " ".join(out)


def place_shapes(ds, xf, nets):
    """footprint shapes -> board shapes; pads on their nets.  Board-outline
    tracks of a footprint (the SMA's edge mark) go to the Document layer, silk
    that lies wholly off the board is dropped."""
    ox, oy = float(ds["head"]["x"]), float(ds["head"]["y"])
    out, pads = [], {}
    for s in ds["shape"]:
        f = s.split("~")
        k = f[0]
        if k == "SVGNODE":
            continue
        if k == "PAD":
            x, y = xf.p(float(f[2]) - ox, float(f[3]) - oy)
            f[2], f[3] = f3(x), f3(y)
            f[7] = nets.get(f[8], "")
            if f[10].strip():
                f[10] = pts(f[10], xf, ox, oy)
            f[11] = str(xf.angle(float(f[11] or 0)))
            f[12] = gid()
            if len(f) > 19 and "," in f[19]:
                hx, hy = (float(t) for t in f[19].split(","))
                hx, hy = xf.p(hx - ox, hy - oy)
                f[19] = "%s,%s" % (f3(hx), f3(hy))
            pads.setdefault(f[8], []).append(dict(layer=f[6], x=(x - OX) / MM, y=(OY - y) / MM,
                                                  w=float(f[4]) / MM, h=float(f[5]) / MM,
                                                  rot=float(f[11]), shape=f[1],
                                                  poly=[float(t) for t in f[10].split()] if f[10].strip() else []))
        elif k == "TRACK":
            if f[2] == "10":
                f[2] = "12"
            f[4] = pts(f[4], xf, ox, oy)
            v = [float(t) for t in f[4].split()]
            if f[2] in ("3", "4") and not all(on_board((v[i] - OX) / MM, (OY - v[i + 1]) / MM)
                                              for i in range(0, len(v) - 1, 2)):
                continue                                 # silk off the board (SMA bodies, plug)
            f[5] = gid()
        elif k == "CIRCLE":
            x, y = xf.p(float(f[1]) - ox, float(f[2]) - oy)
            if f[5] in ("3", "4") and not on_board((x - OX) / MM, (OY - y) / MM):
                continue
            f[1], f[2] = f3(x), f3(y)
            f[6] = gid()
        elif k == "ARC":
            f[4] = path(f[4], xf, ox, oy)
            f[6] = gid()
        elif k == "SOLIDREGION":
            f[3] = path(f[3], xf, ox, oy)
            f[5] = gid()
        elif k == "HOLE":
            x, y = xf.p(float(f[1]) - ox, float(f[2]) - oy)
            f[1], f[2] = f3(x), f3(y)
            f[4] = gid()
        elif k == "RECT":                                # unfilled rectangle -> track
            x, y, w, h = (float(t) for t in f[1:5])
            c = " ".join("%g %g" % q for q in ((x, y), (x + w, y), (x + w, y + h), (x, y + h), (x, y)))
            f = ["TRACK", f[8] or "1", "12" if f[5] == "10" else f[5], "", pts(c, xf, ox, oy), gid(), "0"]
        else:
            raise ValueError("unhandled footprint shape " + k)
        out.append("~".join(f))
    return out, pads


def on_board(x, y, m=0.1):
    return m <= x <= W - m and m <= y <= H - m


# placement: ref -> (rot, x, y of the footprint origin in board mm)
def placement():
    p = {"J1": (90, 1.2, YC)}                   # plug edge at local y = +1.2 mm -> board x = 0
    for ref, x in SMA_S.items():
        p[ref] = (0, x, EDGE_SMA)
    for ref, x in SMA_N.items():
        p[ref] = (180, x, H - EDGE_SMA)
    for ref, y in SMA_E.items():
        p[ref] = (270, W - EDGE_SMA, y)
    p.update({"R4": (0, 28.0, YC - 0.75), "R3": (0, 28.0, YC + 0.75),
              "R1": (0, 31.0, YC - 0.25), "R2": (0, 34.0, YC + 0.25)})
    hx = 25.0                                    # header column (pin 1 at hx - 1.27)
    p.update({"J18": (0, hx, YC - 5.5), "J15": (0, hx, YC - 10.0), "J14": (0, hx, YC - 14.5),
              "J16": (0, hx, YC + 5.5), "J17": (0, hx, YC + 10.0),
              "R6": (270, hx - 1.27, YC - 12.25), "R5": (270, hx + 1.27, YC - 7.75)})
    return p


# ----------------------------------------------------------------- routing (south half)
def south():
    """tracks [(layer, net, width, [(x, y), ...])] and vias [(x, y, net)] of the
    south half, in offsets s = y - YC (mirrored for the north half)."""
    T, V = [], []
    xp = 1.175                                   # plug pad centres (x)

    def t(layer, net, w, *pp):
        T.append((LAYER[layer], net, w, [(x, s) for x, s in pp]))

    # plug GND (A1 / B12 row) and the top shell tab
    t("top", "GND", W_GND, (xp, -2.75), (2.35, -2.75))
    t("bot", "GND", W_GND, (xp, -2.75), (2.35, -2.75))
    V.append((2.35, -2.75, "GND"))
    # SSTX1: top, pair east, turn south at x = 34.25, symmetric split to x = 29 / 39.5
    ys = 14.0 - YC
    t("top", "SSTX1_P", W_HS, (xp, -2.25), (33.5, -2.25), (34.0, -2.75), (34.0, ys), (29.0, ys - 5.0),
      (29.0, 3.5 - YC))
    t("top", "SSTX1_N", W_HS, (xp, -1.75), (33.707, -1.75), (34.5, -2.543), (34.5, ys), (39.5, ys - 5.0),
      (39.5, 3.5 - YC))
    # SSRX1: bottom fan-out to vias, top pair east, turn south at x = 13.25, split to 18.5 (P) / 8 (N)
    t("bot", "SSRX1_P", W_HS, (xp, -2.25), (2.9, -2.25), (4.4, -3.75))
    V.append((4.4, -3.75, "SSRX1_P"))
    t("top", "SSRX1_P", W_HS, (4.4, -3.75), (13.15, -3.75), (13.65, -4.25), (13.65, ys), (18.5, ys - 4.85),
      (18.5, 3.5 - YC))
    t("bot", "SSRX1_N", W_HS, (xp, -1.75), (3.107, -1.75), (6.0, -4.643))
    V.append((6.0, -4.643, "SSRX1_N"))
    t("top", "SSRX1_N", W_HS, (6.0, -4.643), (12.35, -4.643), (12.85, -5.143), (12.85, ys), (8.0, ys - 4.85),
      (8.0, 3.5 - YC))
    # VBUS: A4 + B9 on one via; L3 to the lowest header (J14), and up to the north VBUS via
    t("top", "VBUS", W_LS, (xp, -1.25), (2.35, -1.25))
    t("bot", "VBUS", W_LS, (xp, -1.25), (2.35, -1.25))
    V.append((2.35, -1.25, "VBUS"))
    # CC1: top A5 -> via; L3 -> J15
    t("top", "CC1", W_LS, (xp, -0.75), (3.0, -0.75), (3.5, -1.25))
    V.append((3.5, -1.25, "CC1"))
    t("L3", "CC1", W_LS, (3.5, -1.25), (4.0, -1.75), (22.0, -1.75), (22.5, -2.25), (22.5, -9.5), (23.0, -10.0),
      (23.73, -10.0))
    # SBU2: bottom B8 -> via; L3 -> J18
    t("bot", "SBU2", W_LS, (xp, -0.75), (3.8, -0.75), (4.3, -1.25))
    V.append((4.3, -1.25, "SBU2"))
    t("L3", "SBU2", W_LS, (4.3, -1.25), (23.23, -1.25), (23.73, -1.75), (23.73, -5.5))
    # DN2: bottom B7 -> via; top -> R3 -> east SMA J13 (y = 10.5)
    t("bot", "DN2", W_HS, (xp, -0.25), (4.9, -0.25), (5.4, -0.75), (5.9, -0.75))
    V.append((5.9, -0.75, "DN2"))
    t("top", "DN2", W_HS, (5.9, -0.75), (27.567, -0.75))
    ye = SMA_E["J13"] - YC
    t("top", "DN2_SMA", W_HS, (28.433, -0.75), (43.5, -0.75), (44.0, -1.25), (44.0, ye + 0.5), (44.5, ye),
      (W - PAD_IN + 0.8, ye))
    # DP1: top A6 -> R1 -> east SMA J10 (y = 21.5)
    ye = SMA_E["J10"] - YC
    t("top", "DP1", W_HS, (xp, -0.25), (30.567, -0.25))
    t("top", "DP1_SMA", W_HS, (31.433, -0.25), (45.0, -0.25), (45.5, -0.75), (45.5, ye + 0.5), (46.0, ye),
      (W - PAD_IN + 0.8, ye))
    return T, V


def south_only():
    """parts of the south half without a mirror image: VBUS on L3 to J14, R5 / R6,
    the top shell tab"""
    T, V = [], []
    T.append((LAYER["L3"], "VBUS", W_LS, [(2.35, -1.25), (3.35, -2.25), (21.0, -2.25), (21.5, -2.75),
                                          (21.5, -14.0), (22.0, -14.5), (23.73, -14.5)]))
    T.append((LAYER["L3"], "VBUS", W_LS, [(2.35, -1.25), (2.35, 1.25)]))      # to the north VBUS via
    T.append((LAYER["top"], "GND", W_GND, [(1.175, -3.6), (2.6, -3.6)]))       # shell tab (top, south)
    V.append((2.6, -3.6, "GND"))
    # R6 (VBUS - CC1) between J14 and J15, R5 (CC1 - GND) next to J15 pin 2
    T.append((LAYER["top"], "VBUS", W_LS, [(23.73, -13.003), (23.73, -14.5)]))
    T.append((LAYER["top"], "CC1", W_LS, [(23.73, -11.497), (23.73, -10.0)]))
    T.append((LAYER["top"], "CC1", W_LS, [(26.27, -8.503), (23.73, -8.503), (23.73, -10.0)]))
    T.append((LAYER["top"], "GND", W_LS, [(26.27, -6.997), (27.4, -6.997)]))
    V.append((27.4, -6.997, "GND"))
    return T, V


def north_only():
    T, V = [], []
    T.append((LAYER["bot"], "GND", W_GND, [(1.175, 3.6), (2.6, 3.6)]))       # shell tab (bottom, north)
    V.append((2.6, 3.6, "GND"))
    return T, V


def routes():
    T0, V0 = south()
    tracks, vias = [], []
    for L, n, w, pp in T0:
        tracks.append((L, n, w, [(x, YC + s) for x, s in pp]))
        tracks.append((L, MIRROR[n], w, [(x, YC - s) for x, s in pp]))
    for x, s, n in V0:
        vias += [(x, YC + s, n), (x, YC - s, MIRROR[n])]
    for T1, V1 in (south_only(), north_only()):
        tracks += [(L, n, w, [(x, YC + s) for x, s in pp]) for L, n, w, pp in T1]
        vias += [(x, YC + s, n) for x, s, n in V1]
    # R2 is not the mirror image of R1 (their pads would touch): DN1 re-drawn with R2 at x = 34
    tracks = [t for t in tracks if t[1] not in ("DN1", "DN1_SMA")]
    ye = SMA_E["J11"]
    tracks.append((LAYER["top"], "DN1", W_HS, [(1.175, YC + 0.25), (33.567, YC + 0.25)]))
    tracks.append((LAYER["top"], "DN1_SMA", W_HS, [(34.433, YC + 0.25), (45.0, YC + 0.25), (45.5, YC + 0.75),
                                                   (45.5, ye - 0.5), (46.0, ye), (W - PAD_IN + 0.8, ye)]))
    return tracks, vias


# ----------------------------------------------------------------- length matching
def plen(pp):
    return sum(math.dist(a, b) for a, b in zip(pp, pp[1:]))


BASE = {"SSTX1_P": "SSTX1_P", "SSTX1_N": "SSTX1_N", "SSRX1_P": "SSRX1_P", "SSRX1_N": "SSRX1_N",
        "SSTX2_P": "SSTX2_P", "SSTX2_N": "SSTX2_N", "SSRX2_P": "SSRX2_P", "SSRX2_N": "SSRX2_N",
        "DP1": "DP1", "DP1_SMA": "DP1", "DN1": "DN1", "DN1_SMA": "DN1",
        "DP2": "DP2", "DP2_SMA": "DP2", "DN2": "DN2", "DN2_SMA": "DN2"}
R0402 = 0.866                                   # pad centre distance of the inline 0 ohm links


def net_len(tracks, base):
    """routed length plug pad -> SMA pad of one wire (tracks + inline 0 ohm)"""
    n = sum(plen(pp) for L, net, w, pp in tracks if BASE.get(net) == base)
    return n + (R0402 if base[:2] in ("DP", "DN") else 0.0)


def bumps(pp, extra, side, nb=None):
    """the last segment of pp (vertical, towards the SMA) with nb 45-degree bumps
    of together `extra` mm more length; side: -1 bumps to -x, +1 to +x"""
    (x0, y0), (x1, y1) = pp[-2], pp[-1]
    assert abs(x0 - x1) < 1e-9, "bumps on a vertical segment only"
    d = 1 if y1 > y0 else -1
    nb = nb or max(1, math.ceil(extra / (0.828 * 1.0)))
    a = extra / (0.828 * nb)                     # bump height; extra per bump = 2a(sqrt2 - 1)
    flat, gap = 0.30, 0.40
    span = nb * (2 * a + flat) + (nb - 1) * gap
    start = y0 + d * 0.8
    if abs(y1 - start) < span + 0.5:
        raise SystemExit("no room for %d bump(s) of %.2f mm" % (nb, a))
    out = list(pp[:-1])
    y = start
    out.append((x0, y))
    for k in range(nb):
        out += [(x0 + side * a, y + d * a), (x0 + side * a, y + d * (a + flat)), (x0, y + d * (2 * a + flat))]
        y += d * (2 * a + flat)
        if k < nb - 1:
            y += d * gap
            out.append((x0, y))
    out.append((x1, y1))
    return out


def tune(tracks, corr=None):
    """SuperSpeed: bumps on the shorter wire's last (vertical) segment, away
    from its partner; corr[pair] mm more (or less) than the polyline difference,
    for what rounding the corners changes (main()).  Returns the tracks, the
    length report and {pair: bumped wire}."""
    rep, bumped = [], {}
    corr = corr or {}
    for p, n in PAIRS:
        lp, ln = net_len(tracks, p), net_len(tracks, n)
        if p.startswith("SS") and abs(lp - ln) > 0.005:
            short, other = (p, n) if lp < ln else (n, p)
            bumped[p] = short
            i = max(k for k, t in enumerate(tracks) if t[1] == short)
            j = max(k for k, t in enumerate(tracks) if t[1] == other)
            side = -1 if tracks[i][3][-1][0] < tracks[j][3][-1][0] else 1
            L, net, w, pp = tracks[i]
            tracks[i] = (L, net, w, bumps(pp, max(0.02, abs(lp - ln) + corr.get(p, 0.0)), side))
        rep.append((p, n, lp, ln, net_len(tracks, p), net_len(tracks, n)))
    return tracks, rep, bumped


# ----------------------------------------------------------------- stitching vias
def seg_d(p, a, b):
    dx, dy = b[0] - a[0], b[1] - a[1]
    l2 = dx * dx + dy * dy
    t = 0 if l2 == 0 else max(0, min(1, ((p[0] - a[0]) * dx + (p[1] - a[1]) * dy) / l2))
    return math.hypot(p[0] - a[0] - t * dx, p[1] - a[1] - t * dy)


def pad_d(p, pd):
    """distance from point p to a pad (rectangle / circle), <= 0 inside"""
    if pd["shape"] in ("ELLIPSE", "OVAL") and abs(pd["w"] - pd["h"]) < 1e-6:
        return math.dist(p, (pd["x"], pd["y"])) - pd["w"] / 2
    v = pd["poly"]
    poly = [((v[i] - OX) / MM, (OY - v[i + 1]) / MM) for i in range(0, len(v) - 1, 2)]
    inside = False
    for i in range(len(poly)):
        (x1, y1), (x2, y2) = poly[i], poly[(i + 1) % len(poly)]
        if (y1 > p[1]) != (y2 > p[1]) and p[0] < (x2 - x1) * (p[1] - y1) / (y2 - y1) + x1:
            inside = not inside
    d = min(seg_d(p, poly[i], poly[(i + 1) % len(poly)]) for i in range(len(poly)))
    return -d if inside else d


def stitch(tracks, vias, pads):
    """GND vias: rows beside every high-speed line (0.75 mm off its centre, every
    1.5 mm), a 2 mm grid elsewhere; each kept only with the clearance below"""
    cand = []
    for L, net, w, pp in tracks:
        if w != W_HS:
            continue
        for a, b in zip(pp, pp[1:]):
            l = math.dist(a, b)
            ux, uy = (b[0] - a[0]) / l, (b[1] - a[1]) / l
            for k in range(int(l / 1.5) + 1):
                cx, cy = a[0] + ux * k * 1.5, a[1] + uy * k * 1.5
                cand += [(cx - uy * 0.75, cy + ux * 0.75), (cx + uy * 0.75, cy - ux * 0.75)]
    for i in range(1, int(W / 2)):
        for j in range(1, int(H / 2)):
            cand.append((i * 2.0, j * 2.0))
    # beside each SMA centre pad, at its inner end
    for ref in list(SMA_S) + list(SMA_N) + list(SMA_E):
        c = pads[ref]["1"][0]
        if ref in SMA_E:
            cand += [(W - PAD_IN - 0.2, c["y"] - 1.1), (W - PAD_IN - 0.2, c["y"] + 1.1)]
        else:
            yy = PAD_IN + 0.2 if ref in SMA_S else H - PAD_IN - 0.2
            cand += [(c["x"] - 1.1, yy), (c["x"] + 1.1, yy)]
    other = [(net, w, pp) for L, net, w, pp in tracks if net != "GND"]
    out = []
    r = VIA_D / 2
    for p in cand:
        if not (0.8 <= p[0] <= W - 0.8 and 0.8 <= p[1] <= H - 0.8):
            continue
        if p[0] < 3.2 and abs(p[1] - YC) < 4.5:
            continue                                     # plug fan-out
        ok = all(seg_d(p, a, b) >= r + w / 2 + 0.2 for net, w, pp in other for a, b in zip(pp, pp[1:]))
        ok = ok and all(math.dist(p, (x, y)) >= (VIA_D + 0.25 if n != "GND" else 0.9) for x, y, n in vias + out)
        if ok:
            for ref, pl in pads.items():
                for num, lst in pl.items():
                    for pd in lst:
                        net = G.NETS.get(ref, {}).get(num, "")
                        d = pad_d(p, pd)
                        if d < r + (0.2 if net != "GND" else 0.1):
                            ok = False
                            break
                    if not ok:
                        break
                if not ok:
                    break
        if ok:
            out.append((p[0], p[1], "GND"))
    return out


# ----------------------------------------------------------------- document
def text(x, y, s, size=0.9, layer="3", rot=0):
    ex, ey = E(x, y)
    return "TEXT~L~%s~%s~0.6~%d~~%s~~%s~%s~~~%s~~0" % (f3(ex), f3(ey), rot, layer, f3(size * MM), s, gid())


def build(corr):
    """the complete board with square corners: (doc, placement rows, length report,
    {pair: bumped wire}, number of tracks, vias)"""
    place = placement()
    fps = {}
    for ref, p in G.PARTS.items():
        pd = G.load(p["sym"]).get("packageDetail")
        if not pd:
            raise SystemExit("no footprint for %s" % ref)
        fps[ref] = pd
    missing = set(G.PARTS) - set(place)
    if missing:
        raise SystemExit("not placed: %s" % sorted(missing))

    shapes = []
    outline = [(0, 0), (W, 0), (W, H), (0, H), (0, 0)]
    shapes.append("TRACK~1~10~~%s~%s~0" % (" ".join("%s %s" % tuple(f3(v) for v in E(x, y)) for x, y in outline),
                                           gid()))
    pads, rows = {}, []
    for ref in sorted(place, key=G.refkey):
        rot, x, y = place[ref]
        ds = fps[ref]["dataStr"]
        ex, ey = E(x, y)
        xf = Xf(ex, ey, rot)
        sub, pp = place_shapes(ds, xf, G.NETS.get(ref, {}))
        miss = set(G.NETS.get(ref, {})) - set(pp)
        if miss:
            raise SystemExit("%s: netlist pins without pad: %s" % (ref, sorted(miss)))
        pads[ref] = pp
        part = G.PARTS[ref]
        cp = dict(ds["head"]["c_para"])
        cp.update({"pre": re.sub(r"\d+$", "?", ref), "Manufacturer Part": part["mpn"],
                   "Supplier Part": part["lcsc"], "Value": part["value"]})
        para = "`".join("%s`%s" % (k, str(v).replace("`", "'").replace("~", "-").replace("#@$", ""))
                        for k, v in cp.items())
        head = "LIB~%s~%s~%s~%d~~%s~1~%s~%s~0~~yes~%s~" % (
            f3(ex), f3(ey), para, rot, gid(), fps[ref]["uuid"], fps[ref].get("updateTime", ""),
            fps[ref].get("datastrid", ""))
        lx, ly, show = label(ref, x, y)
        txt = ["TEXT~P~%s~%s~0.6~0~~3~~%s~%s~~%s~%s~~0" % (f3(E(lx, ly)[0]), f3(E(lx, ly)[1]), f3(0.8 * MM), ref,
                                                         "" if show else "none", gid()),
               "TEXT~N~%s~%s~0.4~0~~3~~2.5~%s~~none~%s~~0" % (f3(ex), f3(ey), part["value"], gid())]
        shapes.append("#@$".join([head] + txt + sub))
        rows.append([ref, part["value"], "top", "%.3f" % x, "%.3f" % y, rot])

    tracks, vias = routes()
    tracks, lens, bumped = tune(tracks, corr)
    vias += stitch(tracks, vias, pads)
    for L, net, w, pp in tracks:
        shapes.append("TRACK~%s~%s~%s~%s~%s~0" % (f3(w * MM), L, net,
                                                 " ".join("%s %s" % tuple(f3(v) for v in E(x, y)) for x, y in pp),
                                                 gid()))
    for x, y, net in vias:
        ex, ey = E(x, y)
        shapes.append("VIA~%s~%s~%s~%s~%s~%s~0" % (f3(ex), f3(ey), f3(VIA_D * MM), net, f3(VIA_HOLE / 2 * MM), gid()))
    ring = "M " + " L ".join("%s %s" % tuple(f3(v) for v in E(x, y)) for x, y in outline[:-1]) + " Z"
    for L, c in POUR_CLR.items():
        shapes.append("COPPERAREA~1~%s~GND~%s~%s~solid~%s~direct~none~~0~~~1~1~1~0~0" % (L, ring, f3(c * MM), gid()))
    # SMA launch: L2 / L3 GND cut out under each centre pad (0.9 mm wide), so the pad
    # references the bottom GND (~0.7 mm down) instead of L2 (0.1 mm): ~50 ohm, not ~15
    for ref in list(SMA_S) + list(SMA_N) + list(SMA_E):
        c = pads[ref]["1"][0]
        hw = 0.45 + LAUNCH_GAP
        if ref in SMA_E:
            box = (W - PAD_IN, c["y"] - hw, W, c["y"] + hw)
        elif ref in SMA_S:
            box = (c["x"] - hw, 0, c["x"] + hw, PAD_IN)
        else:
            box = (c["x"] - hw, H - PAD_IN, c["x"] + hw, H)
        x0, y0, x1, y1 = box
        p = "M %s %s L %s %s L %s %s L %s %s Z" % tuple(f3(v) for q in ((x0, y0), (x1, y0), (x1, y1), (x0, y1))
                                                        for v in E(*q))
        for L in ("21", "22"):
            shapes.append("SOLIDREGION~%s~~%s~cutout~%s~~~~0" % (L, p, gid()))
    # bottom solder-mask opening: the spacer's solder area along the three SMA edges
    sp = SPACER_W
    for x0, y0, x1, y1 in ((SP_X0, 0.3, W - 0.3, sp), (SP_X0, H - sp, W - 0.3, H - 0.3), (W - sp, sp, W - 0.3, H - sp)):
        p = "M %s %s L %s %s L %s %s L %s %s Z" % tuple(f3(v) for q in ((x0, y0), (x1, y0), (x1, y1), (x0, y1))
                                                        for v in E(*q))
        shapes.append("SOLIDREGION~8~~%s~solid~%s~~~~0" % (p, gid()))
    # silkscreen
    for ref, x in list(SMA_S.items()) + list(SMA_N.items()):
        net = G.NETS[ref]["1"]
        y = PAD_IN + 0.7 if ref in SMA_S else H - PAD_IN - 1.6
        shapes.append(text(x + 0.9, y, "%s %s" % (ref, net.replace("_SMA", "")), 0.8))
    for ref, y in SMA_E.items():
        shapes.append(text(W - PAD_IN - 6.4, y + 1.3, "%s %s" % (ref, G.NETS[ref]["1"].replace("_SMA", "")), 0.8))
    for ref in ("J14", "J15", "J16", "J17", "J18"):
        _, x, y = place[ref]
        shapes.append(text(x + 2.9, y - 0.4, "%s %s" % (ref, G.NETS[ref]["1"]), 0.8))
    shapes.append(text(3.0, H - 9.0, "USB-C PLUG -> SMA  REV 0.1", 1.0))
    shapes.append(text(3.0, H - 10.6, "0.8 MM 4L, ROW A TOP / B BOTTOM", 0.7))
    shapes.append(text(31.0, 7.0, "BOTTOM: SMA SPACER 0.8 MM", 0.7, "4"))

    layers = list(fps["J1"]["dataStr"]["layers"])
    for i, l in enumerate(layers):
        n = l.split("~")
        if n[0] in ("21", "22"):
            n[3:6] = ["true", "false", "true"]
            n[1] = {"21": "Inner1_GND", "22": "Inner2_LS_GND"}[n[0]]
            layers[i] = "~".join(n)
    oxs, oys = E(0, 0)
    doc = {
        "head": {"docType": "3", "editorVersion": "6.5.61", "newgId": True, "c_para": {}, "x": f3(oxs),
                 "y": f3(oys), "hasIdFlag": True, "importFlag": 0, "transformList": ""},
        "canvas": "CA~1000~1000~#000000~yes~#FFFFFF~3.937~1000~1000~line~0.5~mm~0.1~45~visible~0.5~%s~%s~0~yes"
                  % (f3(oxs), f3(oys)),
        "shape": shapes,
        "layers": layers,
        "BBox": {"x": f3(E(-12, 0)[0]), "y": f3(E(0, H + 14)[1]), "width": f3((W + 26) * MM),
                 "height": f3((H + 28) * MM)},
        "preference": {"hideFootprints": "", "hideNets": ""},
        "DRCRULE": {"Default": {"trackWidth": f3(0.15 * MM), "clearance": f3(CLR * MM),
                                "viaHoleDiameter": f3(VIA_D * MM), "viaHoleD": f3(VIA_HOLE * MM)},
                    "isRealtime": True, "checkObjectToCopperarea": True, "showDRCRangeLine": True},
        "netColors": {},
    }
    doc["DRCRULE"] = {k: ({kk: (float(vv) if isinstance(vv, str) else vv) for kk, vv in v.items()}
                          if isinstance(v, dict) else v) for k, v in doc["DRCRULE"].items()}
    return doc, rows, lens, bumped, len(tracks), vias


# ----------------------------------------------------------------- rounded corners
def doc_lengths(doc):
    """routed length per wire (BASE names) from the document: tracks + arcs
    (exact arc length) + the inline 0 ohm links"""
    out = {}
    for sh in doc["shape"]:
        f = sh.split("~")
        if f[0] == "TRACK" and f[2] in ("1", "2", "21", "22") and f[3] in BASE:
            v = pcbgeo.nums(f[4])
            pp = [pcbgeo.zb(v[i], v[i + 1]) for i in range(0, len(v) - 1, 2)]
            out[BASE[f[3]]] = out.get(BASE[f[3]], 0.0) + plen(pp)
        elif f[0] == "ARC" and f[3] in BASE:
            c, r, a1, sw = pcbgeo.arc_geom(f[4])
            out[BASE[f[3]]] = out.get(BASE[f[3]], 0.0) + r * abs(sw)
    for k in out:
        if k[:2] in ("DP", "DN"):
            out[k] += R0402
    return out


def main():
    """route, round every track corner (round_corners.py of the all-in-one
    board: tangent arcs, radius up to RC.R_SIG, as large as clearance allows),
    measure the rounded lengths, correct the matching bumps; repeat until the
    SuperSpeed skew is below 0.002 mm"""
    RC.CLEAR = CLR + 0.005
    corr = {}
    for it in range(8):
        _gid[0] = 0
        doc, rows, lens, bumped, ntracks, vias = build(corr)
        RC.round_doc(doc)
        L = doc_lengths(doc)
        skew = {p: L[p] - L[n] for p, n in PAIRS}
        worst = max(abs(skew[p]) for p in bumped)
        print("pass %d: SuperSpeed skew after rounding up to %.4f mm" % (it + 1, worst))
        if worst < 0.002:
            break
        for p, short in bumped.items():
            d = skew[p] if short == p else -skew[p]          # bumped wire minus its partner
            corr[p] = corr.get(p, 0.0) - d
    else:
        raise SystemExit("length matching did not converge")
    arcs = sum(1 for sh in doc["shape"] if sh.startswith("ARC~"))
    with open(os.path.join(HERE, "usbc_sma_pcb.json"), "w") as f:
        json.dump(doc, f, ensure_ascii=False)
    with open(os.path.join(HERE, "placement.csv"), "w", newline="") as f:
        w = csv.writer(f)
        w.writerow(["ref", "value", "side", "x_mm", "y_mm", "rot"])
        w.writerows(rows)
    with open(os.path.join(HERE, "lengths.txt"), "w") as f:
        f.write("routed lengths with rounded corners (mm, plug pad centre to SMA pad, incl. 0 ohm links)\n")
        f.write("pair          P (mm)   N (mm)   skew (mm)\n")
        for p, n in PAIRS:
            f.write("%-12s %8.3f %8.3f   %8.4f\n" % (p[:-2] if p.startswith("SS") else p + "/" + n,
                                                    L[p], L[n], L[p] - L[n]))
    print(open(os.path.join(HERE, "lengths.txt")).read().rstrip())
    print("parts %d, %d corners rounded (arcs), vias %d (%d GND), board %.1f x %.1f mm" % (
        len(rows), arcs, len(vias), sum(1 for v in vias if v[2] == "GND"), W, H))


LAUNCH_GAP = 0.45              # inner-plane cut-out beyond each side of the SMA centre pad
SPACER_W = 6.0                  # spacer strip width from the board edge (SMA legs: 5.3 mm)
SP_X0 = SMA_S["J5"] - 5.6       # spacer starts west of the westmost SMA's legs
# designators: SMAs and headers are named by their own silk label (ref + signal);
# the 0 ohm links and the CC resistors get theirs in free space beside the lines
LABEL = {"J1": (0.6, YC + 4.6), "R4": (27.4, YC - 3.7), "R1": (30.4, YC - 3.7), "R3": (27.4, YC + 2.95), "R2": (35.3, YC + 2.95),
         "R5": (27.5, YC - 8.9), "R6": (21.0, YC - 12.6)}


def label(ref, x, y):
    if ref in LABEL:
        return LABEL[ref] + (True,)
    return x, y, ref == "J1"


if __name__ == "__main__":
    main()

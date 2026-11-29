#!/usr/bin/env python3
"""place_labels.py - place the component designators (silkscreen) clear of the pads.

Every footprint's designator (TEXT~P inside its LIB) is moved next to its part so
that the text, as EasyEDA Std draws it, keeps

  - SILK_PAD (0.15 mm, the fab's silkscreen-to-pad minimum) from every pad on its
    side (SMD pads of that side, through-hole pads on both) and from holes,
  - OUTLINE_MARGIN from the board edge,
  - LABEL_GAP from every other designator on the same side.

Candidates are tried around the part's body (pads + footprint silkscreen) on all
four sides, near and a little farther out, horizontal and vertical, at
TEXT_H[0] then the smaller TEXT_H[1]; inside a large body (e.g. an IC between its
pin rows) when there is room.  The cost prefers: close to its own part,
horizontal, the larger text, not over another part's body, not over a via.
Parts with the fewest legal candidates are placed first.  A designator that has
no legal place is hidden (and listed in the report), never put on a pad.

Text geometry (measured from EasyEDA Std 6.5.61's own glyph paths, default
font): the anchor is the left end of the baseline; the glyphs reach 1.01 x
fontSize above it and 0.05 x fontSize below (Q); the width is the sum of the character advances (GLYPH) with
the last character's own width, times fontSize.  Top side: rotation 0 / 90,
bottom side: mirrored (read from below).

  python3 place_labels.py [board.json] [--check] [--preview x0 x1 y0 y1]
     -> the board's designators moved (in place), labels_report.txt

--check only verifies the current designators (exit 1 on a violation);
--check --easyeda also loads the board into the isolated EasyEDA instance
(easyeda_cdp.py) and checks that every glyph it draws lies inside the box
used here.
"""
import argparse
import json
import math
import os
import sys

sys.dont_write_bytecode = True
import pcbgeo                                                  # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))
PCB = os.path.join(HERE, "usb_aio_board_pcb.json")
K = pcbgeo.K

TEXT_H = (1.0, 0.8)             # mm, glyph height (fab minimum 0.8 mm)
STROKE = 0.16                   # mm (fab minimum 0.153)
SILK_PAD = 0.15                 # mm, silkscreen to pad / hole
OUTLINE_MARGIN = 0.3            # mm
LABEL_GAP = 0.15                # mm between designators
BODY_GAP = (0.2, 0.35, 0.6, 1.0, 1.6, 2.4)   # mm from the body box
PLACE_MARGIN = 0.02             # mm added while placing (rounding of the anchor)
TOP_K = 1.01                    # glyph top above the baseline, x fontSize
DESC_K = 0.05                   # below the baseline (the tail of Q), x fontSize

# per character (in units of fontSize): advance to the next character and the
# glyph's own right edge (left edge is 0); EasyEDA Std default font
GLYPH = {
    "A": (1.028, 0.727), "B": (0.937, 0.636), "C": (0.982, 0.682), "D": (0.937, 0.636),
    "E": (0.891, 0.591), "F": (0.891, 0.591), "G": (0.982, 0.682), "H": (0.937, 0.636),
    "I": (0.300, 0.000), "J": (0.754, 0.455), "K": (0.937, 0.636), "L": (0.846, 0.545),
    "M": (1.028, 0.727), "N": (0.937, 0.636), "O": (1.028, 0.727), "P": (0.937, 0.636),
    "Q": (1.028, 0.727), "R": (0.937, 0.636), "S": (0.937, 0.636), "T": (0.937, 0.636),
    "U": (0.937, 0.636), "V": (1.028, 0.727), "W": (1.209, 0.909), "X": (0.937, 0.636),
    "Y": (1.028, 0.727), "Z": (0.937, 0.636), "0": (0.937, 0.636), "1": (0.528, 0.227),
    "2": (0.937, 0.636), "3": (0.937, 0.636), "4": (0.982, 0.682), "5": (0.937, 0.636),
    "6": (0.891, 0.591), "7": (0.937, 0.636), "8": (0.937, 0.636), "9": (0.891, 0.591),
    "_": (1.118, 0.818), "-": (1.118, 0.818), "+": (1.118, 0.818), ".": (0.391, 0.091),
}
B = 2.0                         # mm, bucket size


def text_w(s, fs):
    """glyph extent along the baseline, canvas units."""
    if not s:
        return 0.0
    g = [GLYPH.get(c.upper(), (0.937, 0.636)) for c in s]
    return (sum(a for a, _ in g[:-1]) + g[-1][1]) * fs


def anchor_box(rot, mirror, w, fs):
    """box of the glyphs relative to the anchor, canvas units (y down):
    x0, x1, y0, y1.  u along the text (0..w, -w..0 mirrored), v from the glyph
    top (-TOP_K fs) to the descender (DESC_K fs)."""
    us = (-w, 0.0) if mirror else (0.0, w)
    vs = (-TOP_K * fs, DESC_K * fs)
    pts = []
    for u in us:
        for v in vs:
            x, y = {0: (u, v), 90: (v, -u), 180: (-u, -v), 270: (-v, u)}[rot]
            pts.append((x, y))
    return (min(p[0] for p in pts), max(p[0] for p in pts),
            min(p[1] for p in pts), max(p[1] for p in pts))


# ----------------------------------------------------------------- geometry
def rect_poly(r):
    x0, x1, y0, y1 = r
    return [(x0, y0), (x1, y0), (x1, y1), (x0, y1)]


def rect_shape_gap(r, shp):
    """edge gap between an axis-aligned rectangle (mm) and a pad shape (<0: overlap)."""
    rp = rect_poly(r)
    edges = [(rp[k], rp[(k + 1) % 4]) for k in range(4)]
    if shp[0] == "cap":
        a, b, rad = shp[1], shp[2], shp[3]
        if r[0] <= a[0] <= r[1] and r[2] <= a[1] <= r[3]:
            return -1.0
        return min(pcbgeo.ss(p, q, a, b) for p, q in edges) - rad
    pl = shp[1]
    if any(r[0] <= p[0] <= r[1] and r[2] <= p[1] <= r[3] for p in pl) or \
            any(pcbgeo.inside(p, pl) for p in rp):
        return -1.0
    return min(pcbgeo.ss(p, q, pl[k], pl[(k + 1) % len(pl)])
               for p, q in edges for k in range(len(pl)))


def overlap(a, b, gap=0.0):
    return a[0] < b[1] + gap and b[0] < a[1] + gap and a[2] < b[3] + gap and b[2] < a[3] + gap


def area(a, b):
    return max(0.0, min(a[1], b[1]) - max(a[0], b[0])) * max(0.0, min(a[3], b[3]) - max(a[2], b[2]))


def bkeys(r, m=0.0):
    return [(i, j) for i in range(int((r[0] - m) // B), int((r[1] + m) // B) + 1)
            for j in range(int((r[2] - m) // B), int((r[3] + m) // B) + 1)]


class Index:
    def __init__(self):
        self.b = {}

    def add(self, r, item):
        for k in bkeys(r):
            self.b.setdefault(k, []).append(item)

    def near(self, r, m):
        seen, out = set(), []
        for k in bkeys(r, m):
            for it in self.b.get(k, ()):
                if id(it) not in seen:
                    seen.add(id(it))
                    out.append(it)
        return out


def shape_rect(shp):
    a, b, h = pcbgeo.shape_box(shp)
    return (min(a[0], b[0]) - h, max(a[0], b[0]) + h, min(a[1], b[1]) - h, max(a[1], b[1]) + h)


# ----------------------------------------------------------------- the board
class Board:
    def __init__(self, doc):
        self.doc = doc
        self.parts = []                 # dict(ref, side, body, cx, cy, idx, sub, ti)
        self.outline = None
        self.pads = {"top": Index(), "bottom": Index()}
        self.vias = Index()
        for s in doc["shape"]:
            f = s.split("~")
            if f[0] == "TRACK" and f[2] == "10":
                v = pcbgeo.nums(f[4])
                self.outline = [pcbgeo.zb(v[i], v[i + 1]) for i in range(0, len(v) - 1, 2)]
            elif f[0] == "VIA":
                x, y = pcbgeo.zb(f[1], f[2])
                r = float(f[3]) * K / 2
                self.vias.add((x - r, x + r, y - r, y + r), (x - r, x + r, y - r, y + r))
        _, pads = pcbgeo.parse(doc)
        seen = set()
        for L, n, shp, name in pads:
            if n == "<hole>":           # unplated hole: listed once per layer
                if L != "1":
                    continue
                sides = ("top", "bottom")
            elif L in ("1", "2"):       # through-hole pads are listed on both
                sides = ("top",) if L == "1" else ("bottom",)
            else:
                continue
            key = (L, name, str(shp))
            if key in seen:
                continue
            seen.add(key)
            for sd in sides:
                self.pads[sd].add(shape_rect(shp), (shape_rect(shp), shp, name))
        for i, s in enumerate(doc["shape"]):
            if not s.startswith("LIB~"):
                continue
            sub = s.split("#@$")
            head = sub[0].split("~")
            ti = [k for k, t in enumerate(sub) if t.startswith("TEXT~P~")]
            if not ti:
                continue
            tp = sub[ti[0]].split("~")
            side = "bottom" if tp[7] == "4" or head[7:8] == ["2"] else "top"
            pts = []
            for t in sub[1:]:
                g = t.split("~")
                if g[0] == "PAD":
                    r = shape_rect(pcbgeo.pad_shape(g))
                    pts += [(r[0], r[2]), (r[1], r[3])]
                elif g[0] == "TRACK" and g[2] in ("3", "4"):            # footprint silk
                    v = pcbgeo.nums(g[4])
                    pts += [pcbgeo.zb(v[k], v[k + 1]) for k in range(0, len(v) - 1, 2)]
                elif g[0] == "CIRCLE" and g[5] in ("3", "4"):
                    x, y = pcbgeo.zb(g[1], g[2])
                    r = float(g[3]) * K
                    pts += [(x - r, y - r), (x + r, y + r)]
            if not pts:
                continue
            body = (min(p[0] for p in pts), max(p[0] for p in pts),
                    min(p[1] for p in pts), max(p[1] for p in pts))
            cx, cy = pcbgeo.zb(head[1], head[2])
            self.parts.append(dict(ref=tp[10], side=side, body=body, cx=cx, cy=cy,
                                   idx=i, sub=sub, ti=ti[0]))
        self.bodies = {"top": Index(), "bottom": Index()}
        for p in self.parts:
            self.bodies[p["side"]].add(p["body"], (p["body"], p["ref"]))

    def inside_outline(self, r):
        if not self.outline:
            return True
        ol = self.outline
        if not all(pcbgeo.inside(p, ol) for p in rect_poly(r)):
            return False
        rp = rect_poly(r)
        return min(pcbgeo.ss(rp[k], rp[(k + 1) % 4], ol[j], ol[(j + 1) % len(ol)])
                   for k in range(4) for j in range(len(ol))) >= OUTLINE_MARGIN

    def pad_gap_ok(self, side, r, extra=0.0):
        gap = SILK_PAD + extra
        for pr, shp, name in self.pads[side].near(r, gap + 0.1):
            if overlap(pr, r, gap) and rect_shape_gap(r, shp) < gap:
                return False
        return True


# ----------------------------------------------------------------- candidates
def candidates(b, p):
    """[(cost, rect_mm, rot, h_mm)] legal for pads / outline (not for labels)."""
    x0, x1, y0, y1 = p["body"]
    bw, bh = x1 - x0, y1 - y0
    cx, cy = (x0 + x1) / 2, (y0 + y1) / 2
    out = []
    for si, th in enumerate(TEXT_H):
        fs = th / K / TOP_K
        w = (text_w(p["ref"], fs) * K) + STROKE
        h = th * (TOP_K + DESC_K) / TOP_K + STROKE
        for rot in (0, 90):
            lw, lh = (w, h) if rot == 0 else (h, w)
            spots = []
            for gi, g in enumerate(BODY_GAP):
                # along the side: aligned with the body's start / centre / end, and
                # half / fully past its corners (ax = 0 centred ... 2 past the corner)
                for ax in (-2, -1.5, -1, -0.5, 0, 0.5, 1, 1.5, 2):
                    t = abs(ax)
                    sg = math.copysign(1, ax)
                    xc = cx + sg * min(t, 1) * max(0.0, (bw - lw) / 2) + sg * max(0.0, t - 1) * lw
                    spots.append((xc, y1 + g + lh / 2, gi, t))
                    spots.append((xc, y0 - g - lh / 2, gi, t))
                    yc = cy + sg * min(t, 1) * max(0.0, (bh - lh) / 2) + sg * max(0.0, t - 1) * lh
                    spots.append((x0 - g - lw / 2, yc, gi, t))
                    spots.append((x1 + g + lw / 2, yc, gi, t))
            if bw > lw + 0.4 and bh > lh + 0.4:     # inside a large body
                spots.append((cx, cy, 0, 0))
            for xc, yc, gi, ax in spots:
                r = (xc - lw / 2, xc + lw / 2, yc - lh / 2, yc + lh / 2)
                if not b.inside_outline(r) or not b.pad_gap_ok(p["side"], r, PLACE_MARGIN):
                    continue
                cost = math.hypot(xc - cx, yc - cy) + 0.3 * gi + 0.2 * ax
                cost += 1.5 * (rot == 90) + 2.5 * si
                for br, ref in b.bodies[p["side"]].near(r, 0):
                    if ref != p["ref"]:
                        cost += 4.0 * area(r, br) / (lw * lh)
                for vr in b.vias.near(r, 0):
                    if overlap(vr, r):
                        cost += 0.8
                out.append((cost, r, rot, th))
    out.sort(key=lambda c: c[0])
    return out


def to_text(p, r, rot, th):
    """the TEXT~P string for rectangle r (mm) at rotation rot, glyph height th."""
    f = p["sub"][p["ti"]].split("~")
    fs = th / K / TOP_K
    mirror = p["side"] == "bottom"
    w = text_w(p["ref"], fs)
    bx0, bx1, by0, by1 = anchor_box(rot, mirror, w, fs)
    # rect (mm, y up) -> canvas box; the glyph box sits STROKE / 2 inside it
    s = STROKE / 2
    cx0 = (r[0] + s) / K + pcbgeo.OX
    cy0 = pcbgeo.OY - (r[3] - s) / K          # canvas top (y down)
    ax, ay = cx0 - bx0, cy0 - by0
    f[2], f[3] = "%.4f" % ax, "%.4f" % ay
    f[4] = "%.4g" % (STROKE / K)
    f[5] = str(rot)
    f[6] = "1" if mirror else ""
    f[7] = "4" if mirror else "3"
    f[9] = "%.4g" % fs
    f[11] = ""                                 # glyph path: EasyEDA regenerates it
    f[12] = ""                                 # shown
    return "~".join(f)


def text_rect(t):
    """mm rectangle (with stroke) of an existing TEXT~P string."""
    f = t.split("~")
    fs = float(f[9])
    w = text_w(f[10], fs)
    bx0, bx1, by0, by1 = anchor_box(int(float(f[5] or 0)) % 360, f[6] == "1", w, fs)
    x, y = float(f[2]), float(f[3])
    s = float(f[4]) * K / 2
    return ((x + bx0 - pcbgeo.OX) * K - s, (x + bx1 - pcbgeo.OX) * K + s,
            (pcbgeo.OY - y - by1) * K - s, (pcbgeo.OY - y - by0) * K + s)


# ----------------------------------------------------------------- main
def place(doc):
    b = Board(doc)
    cands = {p["ref"]: candidates(b, p) for p in b.parts}
    order = sorted(b.parts, key=lambda p: (len(cands[p["ref"]]) > 0, len(cands[p["ref"]]),
                                            -(p["body"][1] - p["body"][0]) *
                                            (p["body"][3] - p["body"][2])))
    placed = {"top": Index(), "bottom": Index()}
    hidden, stats = [], {"1.0": 0, "0.8": 0, "rot90": 0, "inside": 0}
    for p in order:
        sub = p["sub"]
        for cost, r, rot, th in cands[p["ref"]]:
            if any(overlap(q, r, LABEL_GAP) for q in placed[p["side"]].near(r, LABEL_GAP)):
                continue
            sub[p["ti"]] = to_text(p, r, rot, th)
            placed[p["side"]].add(r, r)
            stats["%.1f" % th] += 1
            stats["rot90"] += rot == 90
            bx = p["body"]
            stats["inside"] += bx[0] <= r[0] and r[1] <= bx[1] and bx[2] <= r[2] and r[3] <= bx[3]
            break
        else:
            f = sub[p["ti"]].split("~")
            f[12] = "none"
            sub[p["ti"]] = "~".join(f)
            hidden.append(p["ref"])
        doc["shape"][p["idx"]] = "#@$".join(sub)
    return b, hidden, stats


def check(doc):
    """every shown designator clear of pads / holes / outline / other labels."""
    b = Board(doc)
    bad, rects = [], {"top": [], "bottom": []}
    for p in b.parts:
        t = p["sub"][p["ti"]]
        f = t.split("~")
        if f[12] == "none":
            continue
        r = text_rect(t)
        if not b.pad_gap_ok(p["side"], r):
            bad.append("%s: closer than %.2f mm to a pad / hole" % (p["ref"], SILK_PAD))
        if not b.inside_outline(r):
            bad.append("%s: off the board / within %.1f mm of the edge" % (p["ref"], OUTLINE_MARGIN))
        rects[p["side"]].append((r, p["ref"]))
    for side, rs in rects.items():
        idx = Index()
        for r, ref in rs:
            for q, ref2 in idx.near(r, 0):
                if overlap(q, r):
                    bad.append("%s / %s: designators overlap" % (ref, ref2))
            idx.add(r, (r, ref))
    return b, bad


def check_easyeda(path, doc):
    """load into the isolated EasyEDA, compare its glyph paths with text_rect().
    Returns (count, worst overhang in mm, ref)."""
    import re
    import easyeda_cdp
    b = Board(doc)
    mine = {p["ref"]: text_rect(p["sub"][p["ti"]]) for p in b.parts}
    ws = easyeda_cdp.connect()
    easyeda_cdp.load(ws, path, settle=40)
    src = json.loads(ws.ev("JSON.stringify(__api('getSource',{type:'json'}))"))
    worst, n = (-1e9, ""), 0
    for lib in src.get("FOOTPRINT", {}).values():
        for t in lib.get("TEXT", {}).values():
            v = [float(x) for x in re.findall(r"-?\d+\.?\d*", t.get("pathStr", ""))]
            if t.get("type") != "P" or not v or t["text"] not in mine:
                continue
            xs, ys = v[0::2], v[1::2]
            s = float(t["strokeWidth"]) * K / 2
            r = ((min(xs) - pcbgeo.OX) * K - s, (max(xs) - pcbgeo.OX) * K + s,
                 (pcbgeo.OY - max(ys)) * K - s, (pcbgeo.OY - min(ys)) * K + s)
            m = mine[t["text"]]
            worst = max(worst, (max(m[0] - r[0], r[1] - m[1], m[2] - r[2], r[3] - m[3]), t["text"]))
            n += 1
    return n, worst[0], worst[1]


def preview(doc, box, path):
    """SVG of an area: pads grey, designator boxes (top red, bottom blue)."""
    x0, x1, y0, y1 = box
    S = 40.0

    def X(x):
        return (x - x0) * S

    def Y(y):
        return (y1 - y) * S
    b = Board(doc)
    o = ['<svg xmlns="http://www.w3.org/2000/svg" width="%d" height="%d" font-family="sans-serif">'
         % ((x1 - x0) * S, (y1 - y0) * S), '<rect width="100%" height="100%" fill="#1a1a1a"/>']
    for side, col in (("bottom", "#4060a0"), ("top", "#a0a0a0")):
        for pr, shp, name in b.pads[side].near(box, 0):
            if shp[0] == "cap":
                o.append('<line x1="%g" y1="%g" x2="%g" y2="%g" stroke="%s" stroke-width="%g" '
                         'stroke-linecap="round"/>' % (X(shp[1][0]), Y(shp[1][1]), X(shp[2][0]),
                                                       Y(shp[2][1]), col, 2 * shp[3] * S))
            else:
                o.append('<polygon points="%s" fill="%s"/>' % (
                    " ".join("%g,%g" % (X(q[0]), Y(q[1])) for q in shp[1]), col))
    for p in b.parts:
        t = p["sub"][p["ti"]]
        f = t.split("~")
        if f[12] == "none":
            continue
        r = text_rect(t)
        if not overlap(r, box):
            continue
        col = "#ff5050" if p["side"] == "top" else "#50a0ff"
        o.append('<rect x="%g" y="%g" width="%g" height="%g" fill="none" stroke="%s" '
                 'stroke-width="1"/>' % (X(r[0]), Y(r[3]), (r[1] - r[0]) * S, (r[3] - r[2]) * S, col))
        rot = int(float(f[5] or 0))
        fsz = (float(f[9]) * TOP_K * K) * S
        tx, ty = (r[0] + r[1]) / 2, (r[2] + r[3]) / 2
        o.append('<text x="%g" y="%g" font-size="%g" fill="%s" text-anchor="middle" '
                 'dominant-baseline="central"%s>%s</text>' % (
                     X(tx), Y(ty), fsz * 1.2, col,
                     ' transform="rotate(-90 %g %g)"' % (X(tx), Y(ty)) if rot == 90 else "", p["ref"]))
    o.append("</svg>")
    open(path, "w").write("\n".join(o))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("board", nargs="?", default=PCB)
    ap.add_argument("--check", action="store_true", help="only verify the designators")
    ap.add_argument("--easyeda", action="store_true",
                    help="with --check: compare with EasyEDA's own glyphs (isolated instance)")
    ap.add_argument("--out", help="write here instead of in place")
    ap.add_argument("--preview", nargs=4, type=float, metavar=("X0", "X1", "Y0", "Y1"),
                    help="also write labels_preview.svg of this area (mm)")
    a = ap.parse_args()
    doc = json.load(open(a.board))
    if a.check:
        b, bad = check(doc)
        if a.easyeda:
            n, over, ref = check_easyeda(a.board, doc)
            print("EasyEDA drew %d designators; largest glyph overhang past the box: "
                  "%.3f mm (%s)" % (n, over, ref))
            if n != len(b.parts) or over > 0.005:
                bad.append("EasyEDA glyphs outside the computed boxes")
        for x in bad:
            print(x)
        print("labels: %d designators, %d problems -> %s" % (
            len(b.parts), len(bad), "LABELS OK" if not bad else "LABELS FAILED"))
        return 1 if bad else 0
    b, hidden, st = place(doc)
    out = a.out or a.board
    with open(out, "w") as fh:
        json.dump(doc, fh, ensure_ascii=False)
    _, bad = check(doc)
    rep = ["designators: %d parts, %d placed (%d at 1.0 mm, %d at 0.8 mm; %d vertical, "
           "%d inside their part's body), %d hidden" % (
               len(b.parts), len(b.parts) - len(hidden), st["1.0"], st["0.8"], st["rot90"],
               st["inside"], len(hidden)),
           "check: %d problems" % len(bad)] + bad
    if hidden:
        rep.append("hidden (no place clear of the pads), place by hand or leave off:")
        rep.append("  " + " ".join(sorted(hidden, key=lambda r: (r.rstrip("0123456789"),
                                                                 int("0" + r.lstrip("ABCDEFGHIJKLMNOPQRSTUVWXYZ_"))))))
    rp = os.path.join(os.path.dirname(os.path.abspath(out)), "labels_report.txt")
    open(rp, "w").write("\n".join(rep) + "\n")
    print("\n".join(rep))
    if a.preview:
        preview(doc, a.preview, os.path.join(os.path.dirname(os.path.abspath(out)),
                                             "labels_preview.svg"))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())

#!/usr/bin/env python3
"""gen_3d.py - 3D view of usb_aio_board_pcb.json (glTF + HTML viewer + renders).

The footprints carry no 3D models (gen_pcb.py leaves them out; EasyEDA would
fetch them online), so the model is built here from the board itself:

  board       1.6 mm slab cut to the outline; its top / bottom faces are
              textures rendered from the copper, pads, holes, solder mask and
              silkscreen of that side (designators where place_labels.py put
              them): green mask, ENIG pads, copper visible under the mask
  parts       body box over the footprint's component shape (layer 99) or its
              pads + silkscreen, height from the 3D-model name ("-H1.1") or
              PKG_H; two-pin passives with metal end caps, gull-wing ICs with
              leads, a pin-1 dot on ICs; own models for the SMA jacks, pin
              headers, the USB-C socket and the FMC connector J1
  units       mm, Z up, board top at Z = 1.6, origin = the ZedBoard's corner
              (the canvas origin, as in the Gerbers)

Outputs (DIR default build/3d):
  usb_aio_board_3d.glb    glTF 2.0 binary (Blender, Windows 3D Viewer, any
                          glTF viewer; import into a mechanical CAD via glTF)
  usb_aio_board_3d.html   self-contained viewer (WebGL, no internet needed):
                          drag = rotate, right drag / shift drag = pan, wheel =
                          zoom; buttons for top / bottom / iso views, parts on/off
  render_*.png            iso / top / bottom / iso-bottom / front views, rendered
                          with that viewer in the isolated EasyEDA instance's
                          Chromium (easyeda_cdp.py; not while another script uses
                          it); --no-render skips them

  python3 gen_3d.py [--board FILE] [--out DIR] [--px-per-mm 16] [--no-render]
"""
import argparse
import base64
import json
import math
import os
import re
import struct
import subprocess
import sys
import tempfile
import time

sys.dont_write_bytecode = True
import pcbgeo                                                 # noqa: E402
import place_labels                                           # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))
PCB = os.path.join(HERE, "usb_aio_board_pcb.json")
NAME = "usb_aio_board"
K = pcbgeo.K
T = 1.6                                     # board thickness (mm)

# colours (linear-ish sRGB 0..1)
MASK, MASK_CU, ENIG, SILK, HOLE = "#1c6b3a", "#2e8a4e", "#d9b24c", "#f4f4f0", "#141414"
MAT = {   # name: (rgb hex, metallic, roughness)
    "edge": ("#c8b98a", 0.0, 0.8), "ic": ("#1e1e20", 0.0, 0.55), "res": ("#1a1a1a", 0.0, 0.6),
    "cap": ("#b38b5d", 0.0, 0.6), "ind": ("#3b3b3e", 0.0, 0.6), "tin": ("#c9cdd2", 0.9, 0.3),
    "gold": ("#e0b44a", 0.9, 0.25), "led": ("#e8392e", 0.0, 0.3), "white": ("#ededea", 0.0, 0.5),
    "plastic": ("#2a2a2c", 0.0, 0.6), "steel": ("#b8bcc2", 0.9, 0.35), "dot": ("#d8d8d8", 0.0, 0.5),
    "ptfe": ("#f2f2f2", 0.0, 0.4),
}
# body heights (mm) when the 3D-model name has no "-H"
PKG_H = [(r"^R0603", 0.45), (r"^C0603", 0.8), (r"^L0603|IND-SMD", 0.5), (r"LED0603", 0.6),
         (r"SOD-323", 0.9), (r"SOD-523", 0.7), (r"^(V)?QFN", 0.9), (r"HVSSOP|VSSOP|MSOP", 1.1),
         (r"SC-70", 1.0), (r"SOIC", 1.6), (r"TSOT", 0.9), (r"SOT-23", 1.1), (r"SOT-363", 1.0),
         (r"VSON", 0.9), (r"TSSOP", 1.1), (r"OSC-SMD", 0.9), (r"USB-C", 3.2),
         (r"ASP-134604", 5.0)]
GULL = re.compile(r"SOIC|SSOP|MSOP|SOT|SC-70|SOD|TSOT")


def hexrgb(h):
    return [int(h[i:i + 2], 16) / 255.0 for i in (1, 3, 5)]


def natural(ref):
    m = re.match(r"([A-Za-z_]+)(\d*)", ref)
    return (m.group(1), int(m.group(2) or 0)) if m else (ref, 0)


# ----------------------------------------------------------------- meshes
class Mesh:
    def __init__(self):
        self.p, self.n, self.uv, self.i = [], [], [], []

    def tri_list(self, pts, nrm, uvs=None, idx=None):
        b = len(self.p)
        self.p += pts
        self.n += [nrm] * len(pts) if isinstance(nrm[0], (int, float)) else nrm
        if uvs is not None:
            self.uv += uvs
        self.i += [b + k for k in (idx if idx is not None else range(len(pts)))]

    def quad(self, a, b, c, d, nrm):
        self.tri_list([a, b, c, d], nrm, idx=[0, 1, 2, 0, 2, 3])

    def box(self, x0, x1, y0, y1, z0, z1):
        if x1 - x0 <= 0 or y1 - y0 <= 0 or z1 - z0 <= 0:
            return
        P = [(x0, y0, z0), (x1, y0, z0), (x1, y1, z0), (x0, y1, z0),
             (x0, y0, z1), (x1, y0, z1), (x1, y1, z1), (x0, y1, z1)]
        for (a, b, c, d), n in (((4, 5, 6, 7), (0, 0, 1)), ((3, 2, 1, 0), (0, 0, -1)),
                                ((0, 1, 5, 4), (0, -1, 0)), ((2, 3, 7, 6), (0, 1, 0)),
                                ((1, 2, 6, 5), (1, 0, 0)), ((3, 0, 4, 7), (-1, 0, 0))):
            self.quad(P[a], P[b], P[c], P[d], n)

    def cyl(self, cx, cy, r, z0, z1, n=24, caps=True):
        ring = [(cx + r * math.cos(2 * math.pi * k / n), cy + r * math.sin(2 * math.pi * k / n))
                for k in range(n)]
        for k in range(n):
            (ax, ay), (bx, by) = ring[k], ring[(k + 1) % n]
            na = ((ax - cx) / r, (ay - cy) / r, 0)
            nb = ((bx - cx) / r, (by - cy) / r, 0)
            self.tri_list([(ax, ay, z0), (bx, by, z0), (bx, by, z1), (ax, ay, z1)],
                          [na, nb, nb, na], idx=[0, 1, 2, 0, 2, 3])
        if caps:
            for z, nz in ((z1, 1), (z0, -1)):
                pts = [(cx, cy, z)] + [(x, y, z) for x, y in ring]
                idx = []
                for k in range(n):
                    a, b = 1 + k, 1 + (k + 1) % n
                    idx += [0, a, b] if nz > 0 else [0, b, a]
                self.tri_list(pts, (0, 0, nz), idx=idx)


def ear_clip(poly):
    """simple polygon -> triangles (index triples), counter-clockwise."""
    pts = list(poly)
    if pts[0] == pts[-1]:
        pts = pts[:-1]
    area = sum(pts[k][0] * pts[(k + 1) % len(pts)][1] - pts[(k + 1) % len(pts)][0] * pts[k][1]
               for k in range(len(pts)))
    idx = list(range(len(pts)))
    if area < 0:
        idx.reverse()

    def cross(o, a, b):
        return (a[0] - o[0]) * (b[1] - o[1]) - (a[1] - o[1]) * (b[0] - o[0])

    def inside(p, a, b, c):
        return cross(a, b, p) >= 0 and cross(b, c, p) >= 0 and cross(c, a, p) >= 0
    tris, guard = [], 0
    while len(idx) > 3 and guard < 10000:
        guard += 1
        for k in range(len(idx)):
            i0, i1, i2 = idx[k - 1], idx[k], idx[(k + 1) % len(idx)]
            a, b, c = pts[i0], pts[i1], pts[i2]
            if cross(a, b, c) <= 1e-12:
                continue
            if any(inside(pts[j], a, b, c) for j in idx if j not in (i0, i1, i2)):
                continue
            tris.append((i0, i1, i2))
            idx.pop(k)
            break
    if len(idx) == 3:
        tris.append(tuple(idx))
    return pts, tris


# ----------------------------------------------------------------- textures
def side_svg(doc, side, box, ppm):
    """SVG (board mm -> px) of one side as seen from above (bottom side too:
    the texture is mapped in board coordinates, so it reads mirrored from below)."""
    x0, x1, y0, y1 = box
    W, H = (x1 - x0) * ppm, (y1 - y0) * ppm

    def X(x):
        return (x - x0) * ppm

    def Y(y):
        return (y1 - y) * ppm

    def P(q):
        return "%.2f,%.2f" % (X(q[0]), Y(q[1]))
    cu = "1" if side == "top" else "2"
    silk = "3" if side == "top" else "4"
    o = ['<svg xmlns="http://www.w3.org/2000/svg" width="%d" height="%d">' % (W, H)]
    outline = None
    for s in doc["shape"]:
        f = s.split("~")
        if f[0] == "TRACK" and f[2] == "10":
            v = pcbgeo.nums(f[4])
            outline = [pcbgeo.zb(v[i], v[i + 1]) for i in range(0, len(v) - 1, 2)]
    o.append('<polygon points="%s" fill="%s"/>' % (" ".join(P(q) for q in outline), MASK))
    pads, holes = [], []
    for s in doc["shape"]:                    # copper under the mask, vias
        f = s.split("~")
        if f[0] == "TRACK" and f[2] == cu and f[3]:
            v = pcbgeo.nums(f[4])
            pts = [pcbgeo.zb(v[i], v[i + 1]) for i in range(0, len(v) - 1, 2)]
            o.append('<polyline points="%s" fill="none" stroke="%s" stroke-width="%.2f" '
                     'stroke-linecap="round" stroke-linejoin="round"/>' % (
                         " ".join(P(q) for q in pts), MASK_CU, float(f[1]) * K * ppm))
        elif f[0] == "ARC" and f[2] == cu and f[3]:
            pts = pcbgeo.arc_points(f[4])
            o.append('<polyline points="%s" fill="none" stroke="%s" stroke-width="%.2f" '
                     'stroke-linecap="round"/>' % (" ".join(P(q) for q in pts), MASK_CU,
                                                   float(f[1]) * K * ppm))
        elif f[0] == "VIA":
            x, y = pcbgeo.zb(f[1], f[2])
            o.append('<circle cx="%.2f" cy="%.2f" r="%.2f" fill="%s"/>' % (
                X(x), Y(y), float(f[3]) * K / 2 * ppm, MASK_CU))
            holes.append((x, y, float(f[5]) * K, "#0f2f1b"))
        elif f[0] == "HOLE":
            x, y = pcbgeo.zb(f[1], f[2])
            holes.append((x, y, float(f[3]) * K, HOLE))
        if f[0] != "LIB":
            continue
        sub = s.split("#@$")
        for t in sub[1:]:
            g = t.split("~")
            if g[0] == "PAD" and g[6] in (cu, "11"):
                pads.append(pcbgeo.pad_shape(g))
                if g[6] == "11" and float(g[9] or 0) > 0:
                    x, y = pcbgeo.zb(g[2], g[3])
                    holes.append((x, y, float(g[9]) * K, HOLE))
            elif g[0] == "HOLE":
                x, y = pcbgeo.zb(g[1], g[2])
                holes.append((x, y, float(g[3]) * K, HOLE))
            elif g[0] == "TRACK" and g[2] == silk:
                v = pcbgeo.nums(g[4])
                pts = [pcbgeo.zb(v[i], v[i + 1]) for i in range(0, len(v) - 1, 2)]
                o.append('<polyline points="%s" fill="none" stroke="%s" stroke-width="%.2f" '
                         'stroke-linecap="round" stroke-linejoin="round"/>' % (
                             " ".join(P(q) for q in pts), SILK, max(float(g[1]) * K, 0.15) * ppm))
            elif g[0] == "ARC" and g[2] == silk:
                try:
                    pts = pcbgeo.arc_points(g[4])
                except (ValueError, IndexError, ZeroDivisionError):
                    continue
                o.append('<polyline points="%s" fill="none" stroke="%s" stroke-width="%.2f" '
                         'stroke-linecap="round"/>' % (" ".join(P(q) for q in pts), SILK,
                                                       max(float(g[1]) * K, 0.15) * ppm))
            elif g[0] == "CIRCLE" and g[5] == silk:
                x, y = pcbgeo.zb(g[1], g[2])
                o.append('<circle cx="%.2f" cy="%.2f" r="%.2f" fill="none" stroke="%s" '
                         'stroke-width="%.2f"/>' % (X(x), Y(y), float(g[3]) * K * ppm, SILK,
                                                     max(float(g[4]) * K, 0.15) * ppm))
            elif g[0] == "SOLIDREGION" and g[1] == silk:
                v = pcbgeo.nums(re.sub(r"[A-Za-z]", " ", g[3]))
                pts = [pcbgeo.zb(v[i], v[i + 1]) for i in range(0, len(v) - 1, 2)]
                o.append('<polygon points="%s" fill="%s"/>' % (" ".join(P(q) for q in pts), SILK))
            elif g[0] == "TEXT" and g[1] == "P" and g[7] == silk and g[12] != "none":
                r = place_labels.text_rect(t)
                h = float(g[9]) * place_labels.TOP_K * K
                cx, cy = (r[0] + r[1]) / 2, (r[2] + r[3]) / 2
                rot = int(float(g[5] or 0)) % 360
                tr = "translate(%.2f %.2f) rotate(%d)%s" % (
                    X(cx), Y(cy), -rot if side == "top" else rot,
                    " scale(-1 1)" if side == "bottom" else "")
                o.append('<text transform="%s" font-size="%.2f" font-family="DejaVu Sans Mono, '
                         'monospace" fill="%s" text-anchor="middle" dominant-baseline="central" '
                         'textLength="%.2f" lengthAdjust="spacingAndGlyphs">%s</text>' % (
                             tr, h / 0.73 * ppm, SILK,
                             (max(r[1] - r[0], r[3] - r[2]) - 0.16) * ppm, g[10]))
    for shp in pads:
        if shp[0] == "cap":
            o.append('<line x1="%.2f" y1="%.2f" x2="%.2f" y2="%.2f" stroke="%s" '
                     'stroke-width="%.2f" stroke-linecap="round"/>' % (
                         X(shp[1][0]), Y(shp[1][1]), X(shp[2][0]), Y(shp[2][1]), ENIG,
                         2 * shp[3] * ppm))
        else:
            o.append('<polygon points="%s" fill="%s"/>' % (" ".join(P(q) for q in shp[1]), ENIG))
    for x, y, r, c in holes:
        o.append('<circle cx="%.2f" cy="%.2f" r="%.2f" fill="%s"/>' % (X(x), Y(y), r * ppm, c))
    o.append("</svg>")
    return "\n".join(o), outline


def png_of(svg_text):
    with tempfile.TemporaryDirectory() as td:
        sp, pp = os.path.join(td, "t.svg"), os.path.join(td, "t.png")
        open(sp, "w").write(svg_text)
        subprocess.run(["rsvg-convert", "-o", pp, sp], check=True)
        return open(pp, "rb").read()


# ----------------------------------------------------------------- parts
def parts_of(doc):
    out = []
    for s in doc["shape"]:
        if not s.startswith("LIB~"):
            continue
        sub = s.split("#@$")
        head = sub[0].split("~")
        a = dict(zip(head[3].split("`")[0::2], head[3].split("`")[1::2]))
        p = dict(side="bottom" if head[7:8] == ["2"] else "top", pkg=a.get("package", ""),
                 model=a.get("3DModel", ""), ref="?", pads=[], body=[], rot=int(float(head[4] or 0)))
        for t in sub[1:]:
            g = t.split("~")
            if g[0] == "TEXT" and g[1] == "P":
                p["ref"] = g[10]
            elif g[0] == "PAD":
                p["pads"].append((g[8], pcbgeo.pad_shape(g), g[6], float(g[9] or 0) * K))
            elif g[0] == "SOLIDREGION" and g[1] == "99":
                v = pcbgeo.nums(re.sub(r"[A-Za-z]", " ", g[3]))
                p["body"] += [pcbgeo.zb(v[i], v[i + 1]) for i in range(0, len(v) - 1, 2)]
        out.append(p)
    return out


def bbox(pts):
    return (min(q[0] for q in pts), max(q[0] for q in pts), min(q[1] for q in pts),
            max(q[1] for q in pts))


def pad_box(shp):
    a, b, h = pcbgeo.shape_box(shp)
    return (min(a[0], b[0]) - h, max(a[0], b[0]) + h, min(a[1], b[1]) - h, max(a[1], b[1]) + h)


def height(p):
    m = re.search(r"-H(\d+(?:\.\d+)?)", p["model"])
    if m:
        return float(m.group(1))
    for pat, h in PKG_H:
        if re.search(pat, p["pkg"]):
            return h
    return 1.0


def dims(p):
    """body L, W from the package / model name (L along the long side)."""
    m = re.search(r"L(\d+(?:\.\d+)?)-W(\d+(?:\.\d+)?)", p["model"] or p["pkg"])
    return (float(m.group(1)), float(m.group(2))) if m else None


def add_part(M, p):
    ref, pkg = p["ref"], p["pkg"]
    top = p["side"] == "top"
    z0 = T if top else 0.0

    def Z(a, b):                               # heights above the board -> world z range
        return (z0 + a, z0 + b) if top else (z0 - b, z0 - a)
    pb = [pad_box(shp) for num, shp, L, hr in p["pads"]]
    allp = bbox([(b[0], b[2]) for b in pb] + [(b[1], b[3]) for b in pb]) if pb else None
    cx, cy = ((allp[0] + allp[1]) / 2, (allp[2] + allp[3]) / 2) if allp else (0, 0)
    h = height(p)

    if "SMA" in pkg:                            # straight SMA jack, through-hole
        za, zb = Z(0, 1.6)
        M["gold"].box(cx - 3.2, cx + 3.2, cy - 3.2, cy + 3.2, za, zb)
        za, zb = Z(1.6, 9.8)
        M["gold"].cyl(cx, cy, 3.1, za, zb, 28)
        za, zb = Z(9.75, 9.8)
        M["ptfe"].cyl(cx, cy, 2.05, za, zb + (0.01 if top else 0), 24)
        za, zb = Z(9.0, 9.85)
        M["gold"].cyl(cx, cy, 0.45, za, zb, 12)
        for num, shp, L, hr in p["pads"]:      # legs through the board
            x, y = (pad_box(shp)[0] + pad_box(shp)[1]) / 2, (pad_box(shp)[2] + pad_box(shp)[3]) / 2
            M["gold"].box(x - 0.5, x + 0.5, y - 0.5, y + 0.5, -2.5 if top else T, 0 if top else T + 2.5)
        return
    if pkg.startswith("HDR"):                   # pin header: plastic base, gold pins
        za, zb = Z(0, 2.5)
        M["plastic"].box(allp[0] - 0.2, allp[1] + 0.2, allp[2] - 0.2, allp[3] + 0.2, za, zb)
        for num, shp, L, hr in p["pads"]:
            b = pad_box(shp)
            x, y = (b[0] + b[1]) / 2, (b[2] + b[3]) / 2
            za, zb = Z(-3.0 - T, 8.5)
            M["gold"].box(x - 0.32, x + 0.32, y - 0.32, y + 0.32, za, zb)
        return
    body = bbox(p["body"]) if p["body"] else None
    if body is None:                            # from the package size, along the pads
        d = dims(p)
        if d and allp:
            Lb, Wb = d
            if (allp[1] - allp[0]) >= (allp[3] - allp[2]):
                body = (cx - Lb / 2, cx + Lb / 2, cy - Wb / 2, cy + Wb / 2)
            else:
                body = (cx - Wb / 2, cx + Wb / 2, cy - Lb / 2, cy + Lb / 2)
        else:
            body = allp
    if body is None:
        return
    x0, x1, y0, y1 = body
    two = len(p["pads"]) == 2 and re.match(r"^(R|C|FB|L)\d", ref)
    if two:                                     # chip: body + metal end caps
        horiz = (x1 - x0) >= (y1 - y0)
        mat = {"R": "res", "C": "cap", "F": "ind", "L": "ind"}[ref[0]]
        za, zb = Z(0, h)
        e = 0.22 * ((x1 - x0) if horiz else (y1 - y0))
        if horiz:
            M[mat].box(x0 + e, x1 - e, y0, y1, za, zb)
            M["tin"].box(x0, x0 + e, y0, y1, za, zb)
            M["tin"].box(x1 - e, x1, y0, y1, za, zb)
        else:
            M[mat].box(x0, x1, y0 + e, y1 - e, za, zb)
            M["tin"].box(x0, x1, y0, y0 + e, za, zb)
            M["tin"].box(x0, x1, y1 - e, y1, za, zb)
        if ref[0] == "R":                       # white top of a thick-film resistor
            za2, zb2 = Z(h, h + 0.01)
            M["white"].box(x0 + e + 0.05, x1 - e - 0.05, y0 + 0.05, y1 - 0.05, za2, zb2) \
                if horiz else M["white"].box(x0 + 0.05, x1 - 0.05, y0 + e + 0.05, y1 - e - 0.05,
                                             za2, zb2)
        return
    mat = "led" if pkg.startswith("LED") else "steel" if pkg.startswith(("USB", "OSC")) else \
        "plastic" if ref.startswith("J") else "ic"
    lift = 0.1 if GULL.search(pkg) else 0.0
    za, zb = Z(lift, h)
    M[mat].box(x0, x1, y0, y1, za, zb)
    if GULL.search(pkg):                        # leads: pad to body edge, bent down
        for num, shp, L, hr in p["pads"]:
            b = pad_box(shp)
            bx = ((b[0] + b[1]) / 2, (b[2] + b[3]) / 2)
            if x0 <= bx[0] <= x1 and y0 <= bx[1] <= y1:
                continue                        # exposed pad under the body
            w = min(b[1] - b[0], b[3] - b[2]) * 0.55
            if bx[0] < x0 or bx[0] > x1:       # lead along x
                lx0, lx1 = (min(b[0] + 0.1, x0), x0) if bx[0] < x0 else (x1, max(b[1] - 0.1, x1))
                za, zb = Z(0, 0.2)
                M["tin"].box(min(lx0, b[0] + 0.15), lx1, bx[1] - w / 2, bx[1] + w / 2, za, zb)
            else:
                ly0, ly1 = (min(b[2] + 0.1, y0), y0) if bx[1] < y0 else (y1, max(b[3] - 0.1, y1))
                za, zb = Z(0, 0.2)
                M["tin"].box(bx[0] - w / 2, bx[0] + w / 2, min(ly0, b[2] + 0.15), ly1, za, zb)
    if ref[0] in "UQ" and p["pads"]:            # pin-1 dot
        one = [shp for num, shp, L, hr in p["pads"] if num == "1"]
        if one:
            b = pad_box(one[0])
            px, py = (b[0] + b[1]) / 2, (b[2] + b[3]) / 2
            dx = min(max(px, x0 + 0.35), x1 - 0.35)
            dy = min(max(py, y0 + 0.35), y1 - 0.35)
            r = max(0.12, min(x1 - x0, y1 - y0) * 0.08)
            za, zb = Z(h, h + 0.01)
            M["dot"].cyl(dx, dy, r, za, zb, 12)


# ----------------------------------------------------------------- glTF
def build_glb(board_tris, outline, box, tex_top, tex_bot, M):
    x0, x1, y0, y1 = box

    def uv(x, y):
        return ((x - x0) / (x1 - x0), (y1 - y) / (y1 - y0))
    pts, tris = board_tris
    top, bot, edge = Mesh(), Mesh(), Mesh()
    top.tri_list([(x, y, T) for x, y in pts], (0, 0, 1), [uv(x, y) for x, y in pts],
                 [k for t in tris for k in t])
    bot.tri_list([(x, y, 0.0) for x, y in pts], (0, 0, -1), [uv(x, y) for x, y in pts],
                 [k for t in tris for k in (t[0], t[2], t[1])])
    ccw = sum(pts[k][0] * pts[(k + 1) % len(pts)][1] - pts[(k + 1) % len(pts)][0] * pts[k][1]
              for k in range(len(pts))) > 0
    for k in range(len(pts)):
        a, b = pts[k], pts[(k + 1) % len(pts)]
        if not ccw:
            a, b = b, a
        dx, dy = b[0] - a[0], b[1] - a[1]
        n = math.hypot(dx, dy) or 1
        edge.quad((a[0], a[1], 0), (b[0], b[1], 0), (b[0], b[1], T), (a[0], a[1], T),
                  (dy / n, -dx / n, 0))
    meshes = [("board_top", top, "tex_top"), ("board_bottom", bot, "tex_bot"),
              ("board_edge", edge, "edge")] + [(k, m, k) for k, m in M.items() if m.i]

    bin_ = bytearray()
    views, accs = [], []

    def add_view(data, target=None):
        while len(bin_) % 4:
            bin_.append(0)
        off = len(bin_)
        bin_.extend(data)
        v = {"buffer": 0, "byteOffset": off, "byteLength": len(data)}
        if target:
            v["target"] = target
        views.append(v)
        return len(views) - 1

    def add_acc(vals, comps, ctype, target, minmax=False):
        flat = [c for v in vals for c in (v if comps > 1 else (v,))]
        fmt = "<%d%s" % (len(flat), "f" if ctype == 5126 else "I")
        vi = add_view(struct.pack(fmt, *flat), target)
        a = {"bufferView": vi, "componentType": ctype, "count": len(vals),
             "type": {1: "SCALAR", 2: "VEC2", 3: "VEC3"}[comps]}
        if minmax:
            a["min"] = [min(v[k] for v in vals) for k in range(comps)]
            a["max"] = [max(v[k] for v in vals) for k in range(comps)]
        accs.append(a)
        return len(accs) - 1
    images = [{"bufferView": add_view(tex_top), "mimeType": "image/png"},
              {"bufferView": add_view(tex_bot), "mimeType": "image/png"}]
    mats, matidx = [], {}
    for name in ["tex_top", "tex_bot"] + list(MAT):
        if name.startswith("tex"):
            m = {"name": name, "pbrMetallicRoughness": {
                "baseColorTexture": {"index": 0 if name == "tex_top" else 1},
                "metallicFactor": 0.0, "roughnessFactor": 0.55}}
        else:
            c, met, rough = MAT[name]
            m = {"name": name, "pbrMetallicRoughness": {
                "baseColorFactor": hexrgb(c) + [1.0], "metallicFactor": met,
                "roughnessFactor": rough}}
        matidx[name] = len(mats)
        mats.append(m)
    gmeshes, nodes = [], []
    for name, m, mat in meshes:
        attrs = {"POSITION": add_acc(m.p, 3, 5126, 34962, True),
                 "NORMAL": add_acc(m.n, 3, 5126, 34962)}
        if m.uv:
            attrs["TEXCOORD_0"] = add_acc(m.uv, 2, 5126, 34962)
        ind = add_acc(m.i, 1, 5125, 34963)
        gmeshes.append({"name": name, "primitives": [{"attributes": attrs, "indices": ind,
                                                      "material": matidx[mat]}]})
        nodes.append({"name": name, "mesh": len(gmeshes) - 1})
    # Z up (board) -> glTF Y up: rotate -90 deg about X at the root
    root = {"name": NAME, "children": list(range(len(nodes))),
            "rotation": [-math.sqrt(0.5), 0, 0, math.sqrt(0.5)], "scale": [0.001] * 3}
    nodes.append(root)
    while len(bin_) % 4:
        bin_.append(0)
    gltf = {"asset": {"version": "2.0", "generator": "gen_3d.py"},
            "scene": 0, "scenes": [{"nodes": [len(nodes) - 1]}], "nodes": nodes,
            "meshes": gmeshes, "materials": mats, "accessors": accs, "bufferViews": views,
            "buffers": [{"byteLength": len(bin_)}], "images": images,
            "samplers": [{"magFilter": 9729, "minFilter": 9987}],
            "textures": [{"source": 0, "sampler": 0}, {"source": 1, "sampler": 0}]}
    js = json.dumps(gltf, separators=(",", ":")).encode()
    js += b" " * ((4 - len(js) % 4) % 4)
    out = struct.pack("<III", 0x46546C67, 2, 12 + 8 + len(js) + 8 + len(bin_))
    out += struct.pack("<II", len(js), 0x4E4F534A) + js
    out += struct.pack("<II", len(bin_), 0x004E4942) + bytes(bin_)
    return out, sum(len(m.i) // 3 for _, m, _ in meshes)


# ----------------------------------------------------------------- viewer
VIEWER = r"""<!doctype html><html><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>%(title)s - 3D</title>
<style>html,body{margin:0;height:100%%;background:#20242a;overflow:hidden;font:13px sans-serif}
canvas{width:100%%;height:100%%;display:block;cursor:grab}
#ui{position:absolute;left:10px;top:10px;display:flex;gap:6px;flex-wrap:wrap}
#ui button{background:#333a44;color:#e8e8e8;border:1px solid #556;border-radius:4px;padding:5px 10px;cursor:pointer}
#ui button:hover{background:#445}#info{position:absolute;left:10px;bottom:8px;color:#9aa;}
</style></head><body><canvas id="c"></canvas>
<div id="ui"><button data-v="iso">Iso</button><button data-v="top">Top</button>
<button data-v="bottom">Bottom</button><button data-v="isob">Iso bottom</button>
<button data-v="front">Front</button><button id="parts">Parts on/off</button></div>
<div id="info">%(title)s &middot; drag: rotate &middot; right / shift drag: pan &middot; wheel: zoom</div>
<script>
const GLB="%(glb)s";
function b64(s){const b=atob(s),u=new Uint8Array(b.length);for(let i=0;i<b.length;i++)u[i]=b.charCodeAt(i);return u.buffer}
const buf=b64(GLB),dv=new DataView(buf),jl=dv.getUint32(12,true);
const G=JSON.parse(new TextDecoder().decode(new Uint8Array(buf,20,jl)));
const BIN=new Uint8Array(buf,20+jl+8);
const cv=document.getElementById('c'),gl=cv.getContext('webgl',{antialias:true,preserveDrawingBuffer:true});
gl.getExtension('OES_element_index_uint');
const vs=`attribute vec3 p;attribute vec3 n;attribute vec2 t;uniform mat4 M;uniform mat4 V;
varying vec3 vn;varying vec2 vt;varying vec3 vp;void main(){vn=n;vt=t;vp=p;gl_Position=M*vec4(p,1.0);}`;
const fs=`precision highp float;varying vec3 vn;varying vec2 vt;varying vec3 vp;uniform vec4 col;uniform float met;
uniform sampler2D tx;uniform bool ut;uniform vec3 eye;void main(){vec3 N=normalize(vn);vec3 base=ut?texture2D(tx,vt).rgb:col.rgb;
vec3 L1=normalize(vec3(0.4,-0.5,0.9)),L2=normalize(vec3(-0.6,0.4,0.5)),L3=normalize(vec3(0.2,0.3,-0.9));
vec3 E=normalize(eye-vp);float d=max(dot(N,L1),0.0)*0.75+max(dot(N,L2),0.0)*0.35+max(dot(N,L3),0.0)*0.35;
vec3 H=normalize(L1+E);float s=pow(max(dot(N,H),0.0),mix(24.0,60.0,met))*mix(0.15,0.9,met);
vec3 c=base*(0.28+d)+s*mix(vec3(1.0),base,met);gl_FragColor=vec4(pow(c,vec3(1.0/1.1)),1.0);}`;
function sh(t,s){const o=gl.createShader(t);gl.shaderSource(o,s);gl.compileShader(o);return o}
const pr=gl.createProgram();gl.attachShader(pr,sh(gl.VERTEX_SHADER,vs));gl.attachShader(pr,sh(gl.FRAGMENT_SHADER,fs));gl.linkProgram(pr);gl.useProgram(pr);
const loc=n=>gl.getUniformLocation(pr,n),A={p:gl.getAttribLocation(pr,'p'),n:gl.getAttribLocation(pr,'n'),t:gl.getAttribLocation(pr,'t')};
function view(i){const v=G.bufferViews[i];return BIN.subarray(v.byteOffset,v.byteOffset+v.byteLength)}
function acc(i){const a=G.accessors[i],u=view(a.bufferView),c={SCALAR:1,VEC2:2,VEC3:3}[a.type];
 return a.componentType==5126?new Float32Array(u.buffer,u.byteOffset,a.count*c):new Uint32Array(u.buffer,u.byteOffset,a.count)}
function vbo(d,tg){const b=gl.createBuffer();gl.bindBuffer(tg||gl.ARRAY_BUFFER,b);gl.bufferData(tg||gl.ARRAY_BUFFER,d,gl.STATIC_DRAW);return b}
const texs=[];let pending=G.images.length;
const pot=v=>Math.min(gl.getParameter(gl.MAX_TEXTURE_SIZE),1<<Math.ceil(Math.log2(v)));
G.images.forEach((im,k)=>{const img=new Image();img.onload=()=>{const t=gl.createTexture();gl.bindTexture(gl.TEXTURE_2D,t);
 const cvt=document.createElement('canvas');cvt.width=pot(img.width);cvt.height=pot(img.height);  // WebGL1 mipmaps: 2^n sides
 cvt.getContext('2d').drawImage(img,0,0,cvt.width,cvt.height);
 gl.texImage2D(gl.TEXTURE_2D,0,gl.RGBA,gl.RGBA,gl.UNSIGNED_BYTE,cvt);gl.generateMipmap(gl.TEXTURE_2D);
 gl.texParameteri(gl.TEXTURE_2D,gl.TEXTURE_MIN_FILTER,gl.LINEAR_MIPMAP_LINEAR);
 const af=gl.getExtension('EXT_texture_filter_anisotropic');if(af)gl.texParameterf(gl.TEXTURE_2D,af.TEXTURE_MAX_ANISOTROPY_EXT,8);
 texs[k]=t;if(--pending==0){window.__ready=1;draw()}};
 img.src=URL.createObjectURL(new Blob([view(im.bufferView)],{type:'image/png'}))});
const D=G.meshes.map(m=>{const pm=m.primitives[0],a=pm.attributes,mt=G.materials[pm.material].pbrMetallicRoughness;
 return {name:m.name,p:vbo(acc(a.POSITION)),n:vbo(acc(a.NORMAL)),t:a.TEXCOORD_0!=null?vbo(acc(a.TEXCOORD_0)):null,
 i:vbo(acc(pm.indices),gl.ELEMENT_ARRAY_BUFFER),c:G.accessors[pm.indices].count,
 col:mt.baseColorFactor||[1,1,1,1],tex:mt.baseColorTexture?mt.baseColorTexture.index:-1,met:mt.metallicFactor||0,
 part:!m.name.startsWith('board')}});
let bb=[1e9,1e9,1e9,-1e9,-1e9,-1e9];G.meshes.forEach(m=>{const a=G.accessors[m.primitives[0].attributes.POSITION];
 for(let k=0;k<3;k++){bb[k]=Math.min(bb[k],a.min[k]);bb[k+3]=Math.max(bb[k+3],a.max[k])}});
const C=[(bb[0]+bb[3])/2,(bb[1]+bb[4])/2,0.8],R=Math.hypot(bb[3]-bb[0],bb[4]-bb[1])/2;
let cam={yaw:-0.6,pitch:0.75,dist:R*2.3,tx:C[0],ty:C[1],tz:C[2]},showParts=true;
const VIEWS={iso:[-0.6,0.75],top:[0,1.5707],bottom:[0,-1.5707],isob:[-0.6,-0.75],front:[0,0.12]};
function setView(v){const q=VIEWS[v];cam.yaw=q[0];cam.pitch=q[1];cam.dist=R*(v=='top'||v=='bottom'?2.05:2.3);cam.tx=C[0];cam.ty=C[1];cam.tz=C[2];draw()}
function mul(a,b){const o=new Float32Array(16);for(let i=0;i<4;i++)for(let j=0;j<4;j++){let s=0;for(let k=0;k<4;k++)s+=a[k*4+j]*b[i*4+k];o[i*4+j]=s}return o}
function look(e,c,u){const z=norm(sub(e,c)),x=norm(cr(u,z)),y=cr(z,x);
 return new Float32Array([x[0],y[0],z[0],0,x[1],y[1],z[1],0,x[2],y[2],z[2],0,-dot(x,e),-dot(y,e),-dot(z,e),1])}
function persp(f,a,n,fa){const t=1/Math.tan(f/2);return new Float32Array([t/a,0,0,0,0,t,0,0,0,0,(fa+n)/(n-fa),-1,0,0,2*fa*n/(n-fa),0])}
const sub=(a,b)=>[a[0]-b[0],a[1]-b[1],a[2]-b[2]],dot=(a,b)=>a[0]*b[0]+a[1]*b[1]+a[2]*b[2],
 cr=(a,b)=>[a[1]*b[2]-a[2]*b[1],a[2]*b[0]-a[0]*b[2],a[0]*b[1]-a[1]*b[0]],norm=a=>{const l=Math.hypot(...a)||1;return[a[0]/l,a[1]/l,a[2]/l]};
function eyePos(){const cp=Math.cos(cam.pitch),sp=Math.sin(cam.pitch);
 return [cam.tx+cam.dist*cp*Math.sin(cam.yaw),cam.ty-cam.dist*cp*Math.cos(cam.yaw),cam.tz+cam.dist*sp]}
function draw(){if(pending>0)return;const w=cv.clientWidth*devicePixelRatio,h=cv.clientHeight*devicePixelRatio;
 if(cv.width!=w||cv.height!=h){cv.width=w;cv.height=h}gl.viewport(0,0,w,h);gl.clearColor(0.125,0.14,0.165,1);
 gl.clear(gl.COLOR_BUFFER_BIT|gl.DEPTH_BUFFER_BIT);gl.enable(gl.DEPTH_TEST);
 const e=eyePos(),up=Math.abs(Math.cos(cam.pitch))<1e-3?[Math.sin(cam.yaw)*-Math.sign(cam.pitch),Math.cos(cam.yaw)*Math.sign(cam.pitch),0]:[0,0,1];
 const V=look(e,[cam.tx,cam.ty,cam.tz],up),P=persp(0.6,w/h,cam.dist*0.02,cam.dist*4);
 gl.uniformMatrix4fv(loc('M'),false,mul(P,V));gl.uniform3fv(loc('eye'),e);
 for(const m of D){if(m.part&&!showParts)continue;gl.bindBuffer(gl.ARRAY_BUFFER,m.p);gl.enableVertexAttribArray(A.p);gl.vertexAttribPointer(A.p,3,gl.FLOAT,false,0,0);
  gl.bindBuffer(gl.ARRAY_BUFFER,m.n);gl.enableVertexAttribArray(A.n);gl.vertexAttribPointer(A.n,3,gl.FLOAT,false,0,0);
  if(m.t){gl.bindBuffer(gl.ARRAY_BUFFER,m.t);gl.enableVertexAttribArray(A.t);gl.vertexAttribPointer(A.t,2,gl.FLOAT,false,0,0)}else gl.disableVertexAttribArray(A.t);
  gl.uniform1i(loc('ut'),m.tex>=0);if(m.tex>=0){gl.activeTexture(gl.TEXTURE0);gl.bindTexture(gl.TEXTURE_2D,texs[m.tex]);gl.uniform1i(loc('tx'),0)}
  gl.uniform4fv(loc('col'),m.col);gl.uniform1f(loc('met'),m.met);gl.bindBuffer(gl.ELEMENT_ARRAY_BUFFER,m.i);gl.drawElements(gl.TRIANGLES,m.c,gl.UNSIGNED_INT,0)}}
let drag=null;cv.addEventListener('contextmenu',e=>e.preventDefault());
cv.addEventListener('mousedown',e=>{drag={x:e.clientX,y:e.clientY,pan:e.button==2||e.shiftKey}});
addEventListener('mouseup',()=>drag=null);
addEventListener('mousemove',e=>{if(!drag)return;const dx=e.clientX-drag.x,dy=e.clientY-drag.y;drag.x=e.clientX;drag.y=e.clientY;
 if(drag.pan){const s=cam.dist/cv.clientHeight*0.62,cy=Math.cos(cam.yaw),sy=Math.sin(cam.yaw);
  cam.tx-=(dx*cy-dy*sy*Math.sin(cam.pitch))*s;cam.ty-=(dx*sy+dy*cy*Math.sin(cam.pitch))*s;cam.tz+=dy*Math.cos(cam.pitch)*s}
 else{cam.yaw+=dx*0.006;cam.pitch=Math.max(-1.5707,Math.min(1.5707,cam.pitch+dy*0.006))}draw()});
cv.addEventListener('wheel',e=>{e.preventDefault();cam.dist*=Math.exp(e.deltaY*0.0012);draw()},{passive:false});
document.querySelectorAll('[data-v]').forEach(b=>b.onclick=()=>setView(b.dataset.v));
document.getElementById('parts').onclick=()=>{showParts=!showParts;draw()};
addEventListener('resize',draw);
const h0=location.hash.slice(1);if(h0&&VIEWS[h0])setView(h0);
window.__setView=v=>{setView(v);return 1};
</script></body></html>
"""


def render(html_path, out_dir, views, size=(1600, 1000)):
    """PNG of each view: the viewer as a full-window srcdoc iframe over the
    isolated EasyEDA instance's editor page (Electron allows no new tabs or
    windows there), screenshot, iframe removed again."""
    import easyeda_cdp
    ws = easyeda_cdp.connect()
    ws.call("Emulation.setDeviceMetricsOverride", {"width": size[0], "height": size[1],
                                                   "deviceScaleFactor": 1, "mobile": False})
    ws.call("Runtime.evaluate", {"expression": "window.__h3d=" + json.dumps(open(html_path).read())
                                 + ";1"})
    ws.ev("""(function(){var f=document.createElement('iframe');f.id='__v3d';
      f.style.cssText='position:fixed;left:0;top:0;width:%dpx;height:%dpx;border:0;z-index:2147483647;background:#202428';
      f.srcdoc=window.__h3d;document.body.appendChild(f);delete window.__h3d;return 1})()""" % size)
    files = []
    try:
        for _ in range(120):
            if ws.ev("(function(){var f=document.getElementById('__v3d');"
                     "return !!(f&&f.contentWindow&&f.contentWindow.__ready===1)})()"):
                break
            time.sleep(1)
        else:
            raise RuntimeError("3D viewer did not load")
        ws.ev("(function(){var d=document.getElementById('__v3d').contentDocument;"
              "d.getElementById('ui').style.display='none';d.getElementById('info').style.display='none';"
              "return 1})()")
        for v in views:
            ws.ev("document.getElementById('__v3d').contentWindow.__setView(%s)" % json.dumps(v))
            time.sleep(1.5)
            r = ws.call("Page.captureScreenshot", {"format": "png", "clip": {
                "x": 0, "y": 0, "width": size[0], "height": size[1], "scale": 1}})
            data = r.get("result", {}).get("data")
            if data:
                p = os.path.join(out_dir, "render_%s.png" % v)
                open(p, "wb").write(base64.b64decode(data))
                files.append(p)
    finally:
        ws.ev("(function(){var f=document.getElementById('__v3d');if(f)f.remove();return 1})()")
        ws.call("Emulation.clearDeviceMetricsOverride")
    return files


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--board", default=PCB)
    ap.add_argument("--out", default=os.path.join(HERE, "build", "3d"))
    ap.add_argument("--px-per-mm", type=float, default=16.0, help="texture resolution")
    ap.add_argument("--no-render", action="store_true")
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    doc = json.load(open(a.board))
    svg_top, outline = side_svg(doc, "top", (0, 1, 0, 1), 1)      # outline only
    box = bbox(outline)
    box = (box[0] - 0.01, box[1] + 0.01, box[2] - 0.01, box[3] + 0.01)
    ppm = min(a.px_per_mm, 8000 / max(box[1] - box[0], box[3] - box[2]))
    tex_top = png_of(side_svg(doc, "top", box, ppm)[0])
    tex_bot = png_of(side_svg(doc, "bottom", box, ppm)[0])
    M = {k: Mesh() for k in MAT if k != "edge"}
    parts = parts_of(doc)
    for p in parts:
        add_part(M, p)
    pts, tris = ear_clip(outline)
    glb, ntri = build_glb((pts, tris), outline, box, tex_top, tex_bot, M)
    gp = os.path.join(a.out, NAME + "_3d.glb")
    open(gp, "wb").write(glb)
    hp = os.path.join(a.out, NAME + "_3d.html")
    open(hp, "w").write(VIEWER % {"title": "USB 2.0 AFE all-in-one board",
                                  "glb": base64.b64encode(glb).decode()})
    print("%s: %d parts, %d triangles, textures %d x %d px (%.0f px/mm), %.1f MB" % (
        gp, len(parts), ntri, round((box[1] - box[0]) * ppm), round((box[3] - box[2]) * ppm), ppm,
        len(glb) / 1e6))
    print("%s: viewer" % hp)
    if not a.no_render:
        for f in render(os.path.abspath(hp), a.out, ["iso", "top", "bottom", "isob", "front"]):
            print(f)
    return 0


if __name__ == "__main__":
    sys.exit(main())

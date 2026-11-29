#!/usr/bin/env python3
"""gen_assembly.py - assembly drawings of usb_aio_board_pcb.json (PDF).

One A3 landscape PDF, vector, text searchable:

  sheet 1      TOP side, whole board
  sheet 2      BOTTOM side, whole board, as seen from below (mirrored)
  sheets 3..   TOP, then BOTTOM side enlarged, the board cut into TILES
               (columns x rows) tiles, each with a 3 mm overlap; a key map
               shows the tile
  last sheets  parts list: designator, value, package, LCSC part, side, sheet

Per part (only the parts of the sheet's side; through-hole pads of the other
side are drawn too, they go through the board):
  - body: the footprint's component shape (layer 99) if it has one, else its
    silkscreen outline (layer 3 / 4) and the pad extent
  - pads (outlined), pin 1 (or A1 / C1) filled for polarized parts (U, Q, D, LED, J, Y, X,
    and any part with more than two pads), plus a small triangle pointing at it
  - designator centred in the body, sized to fit (rotated along a tall body),
    on the enlarged sheets with the value below when there is room

  python3 gen_assembly.py [--board FILE] [--out DIR] [--tiles 2x2]
      -> DIR/usb_aio_board_assembly.pdf (+ the sheets as SVG in DIR/assembly/)
         (DIR default build/fab)

Needs rsvg-convert (librsvg) for the PDF.
"""
import argparse
import datetime
import json
import math
import os
import re
import subprocess
import sys

sys.dont_write_bytecode = True
import pcbgeo                                                 # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))
PCB = os.path.join(HERE, "usb_aio_board_pcb.json")
NAME = "usb_aio_board"
TITLE = "USB 2.0 AFE all-in-one board"
K = pcbgeo.K
PAGE = (420.0, 297.0)                    # mm, A3 landscape
MARGIN = 10.0
TB_H = 22.0                              # title block height
POLAR = re.compile(r"^(U|Q|D|LED|J|Y|X)\d")
TXT_MIN, TXT_MAX = 0.35, 2.2             # mm on the board, designator height
OVERLAP = 3.0                            # mm between tiles


def natural(ref):
    m = re.match(r"([A-Za-z_]+)(\d*)", ref)
    return (m.group(1), int(m.group(2) or 0)) if m else (ref, 0)


def esc(s):
    return s.replace("&", "&amp;").replace("<", "&lt;").replace(">", "&gt;")


# ----------------------------------------------------------------- board model
def path_pts(path):
    """M/L polyline path (canvas) -> mm points (arcs in regions: end points)."""
    v = pcbgeo.nums(re.sub(r"[A-Za-z]", " ", path))
    return [pcbgeo.zb(v[i], v[i + 1]) for i in range(0, len(v) - 1, 2)]


def read_board(doc):
    parts, outline, holes = [], None, []
    for s in doc["shape"]:
        f = s.split("~")
        if f[0] == "TRACK" and f[2] == "10":
            v = pcbgeo.nums(f[4])
            outline = [pcbgeo.zb(v[i], v[i + 1]) for i in range(0, len(v) - 1, 2)]
        elif f[0] == "HOLE":
            x, y = pcbgeo.zb(f[1], f[2])
            holes.append((x, y, float(f[3]) * K))
        if f[0] != "LIB":
            continue
        sub = s.split("#@$")
        head = sub[0].split("~")
        attr = head[3].split("`")
        a = dict(zip(attr[0::2], attr[1::2]))
        side = "bottom" if head[7:8] == ["2"] else "top"
        p = dict(side=side, value=a.get("Value", ""), package=a.get("package", ""),
                 lcsc=a.get("Supplier Part", ""), ref="?", pads=[], body=[], silk=[],
                 lines=[], circles=[], tht=False)
        silk = ("3", "4")
        for t in sub[1:]:
            g = t.split("~")
            if g[0] == "TEXT" and g[1] == "P":
                p["ref"] = g[10]
            elif g[0] == "PAD":
                p["pads"].append((g[8], pcbgeo.pad_shape(g), g[6]))
                p["tht"] |= g[6] == "11"
            elif g[0] == "HOLE":
                x, y = pcbgeo.zb(g[1], g[2])
                holes.append((x, y, float(g[3]) * K))
            elif g[0] == "SOLIDREGION" and g[1] == "99":
                p["body"].append(path_pts(g[3]))
            elif g[0] == "TRACK" and g[2] in silk:
                v = pcbgeo.nums(g[4])
                p["lines"].append(([pcbgeo.zb(v[i], v[i + 1]) for i in range(0, len(v) - 1, 2)],
                                   float(g[1]) * K))
            elif g[0] == "ARC" and g[2] in silk:
                try:
                    p["lines"].append((pcbgeo.arc_points(g[4]), float(g[1]) * K))
                except (ValueError, IndexError, ZeroDivisionError):
                    pass
            elif g[0] == "CIRCLE" and g[5] in silk + ("101",):
                x, y = pcbgeo.zb(g[1], g[2])
                p["circles"].append((x, y, float(g[3]) * K, g[5] == "101"))
        pts = [q for poly in p["body"] for q in poly]
        pts += [q for ln, w in p["lines"] for q in ln]
        for num, shp, L in p["pads"]:
            a0, b0, h = pcbgeo.shape_box(shp)
            pts += [(min(a0[0], b0[0]) - h, min(a0[1], b0[1]) - h),
                    (max(a0[0], b0[0]) + h, max(a0[1], b0[1]) + h)]
        if not pts:
            continue
        p["box"] = (min(q[0] for q in pts), max(q[0] for q in pts),
                    min(q[1] for q in pts), max(q[1] for q in pts))
        # the text goes into the body proper: component shape, else silkscreen
        inner = [q for poly in p["body"] for q in poly] or [q for ln, w in p["lines"] for q in ln]
        ib = (min(q[0] for q in inner), max(q[0] for q in inner),
              min(q[1] for q in inner), max(q[1] for q in inner)) if inner else p["box"]
        if (ib[1] - ib[0]) * (ib[3] - ib[2]) < 0.25 * (p["box"][1] - p["box"][0]) * \
                (p["box"][3] - p["box"][2]):
            ib = p["box"]                     # a tiny mark only: use the whole footprint
        p["ibox"] = ib
        parts.append(p)
    return parts, outline, holes


# ----------------------------------------------------------------- one sheet
class Sheet:
    """mm on the board -> mm on the page; mirrored for the bottom view."""

    def __init__(self, view, mirror, area):
        self.view = view                      # (x0, x1, y0, y1) board mm shown
        self.mirror = mirror
        x0, x1, y0, y1 = view
        aw, ah = area[2] - area[0], area[3] - area[1]
        self.s = min(aw / (x1 - x0), ah / (y1 - y0))
        self.ox = area[0] + (aw - (x1 - x0) * self.s) / 2
        self.oy = area[1] + (ah - (y1 - y0) * self.s) / 2
        self.o = []

    def X(self, x):
        x0, x1 = self.view[0], self.view[1]
        return self.ox + ((x1 - x) if self.mirror else (x - x0)) * self.s

    def Y(self, y):
        return self.oy + (self.view[3] - y) * self.s

    def P(self, q):
        return "%.3f,%.3f" % (self.X(q[0]), self.Y(q[1]))

    def poly(self, pts, close, stroke, w, fill="none", extra=""):
        tag = "polygon" if close else "polyline"
        self.o.append('<%s points="%s" fill="%s" stroke="%s" stroke-width="%.3f" '
                      'stroke-linejoin="round" stroke-linecap="round"%s/>' % (
                          tag, " ".join(self.P(q) for q in pts), fill, stroke, w, extra))

    def text(self, x, y, s, size, rot=0, color="#000", weight="normal", anchor="middle"):
        X, Y = self.X(x), self.Y(y)
        tr = ' transform="rotate(%d %.3f %.3f)"' % (rot, X, Y) if rot else ""
        self.o.append('<text x="%.3f" y="%.3f" font-size="%.3f" font-family="DejaVu Sans, sans-serif" '
                      'font-weight="%s" fill="%s" text-anchor="%s" dominant-baseline="central" '
                      'stroke="#fff" stroke-width="%.3f" stroke-opacity="0.85" '
                      'style="paint-order:stroke"%s>%s</text>' % (
                          X, Y, size, weight, color, anchor, size * 0.16, tr, esc(s)))


def pad_pts(shp, n=10):
    if shp[0] == "poly":
        return shp[1], True
    a, b, r = shp[1], shp[2], shp[3]
    ang = math.atan2(b[1] - a[1], b[0] - a[0])
    out = []
    for c, a0 in ((b, ang - math.pi / 2), (a, ang + math.pi / 2)):
        for k in range(n + 1):
            t = a0 + math.pi * k / n
            out.append((c[0] + r * math.cos(t), c[1] + r * math.sin(t)))
    return out, True


def draw_part(sh, p, side, detail):
    bx = p["box"]
    w_line = max(0.12, 0.08 * sh.s)
    # body
    if p["body"] and side == "top":
        for poly in p["body"]:
            sh.poly(poly, True, "#555", w_line * 0.8, fill="#eef2f7")
    else:
        sh.poly([(bx[0], bx[2]), (bx[1], bx[2]), (bx[1], bx[3]), (bx[0], bx[3])], True,
                "#999", w_line * 0.6, fill="#f4f6f9", extra=' stroke-dasharray="%.2f,%.2f"' % (
                    0.6, 0.4))
    for ln, w in p["lines"]:
        sh.poly(ln, False, "#333", max(w * sh.s, w_line))
    for x, y, r, pol in p["circles"]:
        if not pol:
            sh.o.append('<circle cx="%.3f" cy="%.3f" r="%.3f" fill="none" stroke="#333" '
                        'stroke-width="%.3f"/>' % (sh.X(x), sh.Y(y), r * sh.s, w_line))
    # pads (this side, or through-hole)
    mine = "1" if side == "top" else "2"
    polar = bool(POLAR.match(p["ref"])) or len(p["pads"]) > 2
    pin1 = None
    names = {num for num, shp, L in p["pads"]}
    first = next((n for n in ("1", "A1", "C1") if n in names), None)
    for num, shp, L in p["pads"]:
        if L not in (mine, "11"):
            continue
        pts, _ = pad_pts(shp)
        is1 = num == first and polar
        sh.poly(pts, True, "#7a5c00" if is1 else "#8a8a8a", w_line * 0.7,
                fill="#d4a017" if is1 else "#dcdcdc")
        if is1:
            pin1 = (sum(q[0] for q in pts) / len(pts), sum(q[1] for q in pts) / len(pts))
    if pin1:                                  # triangle outside the body, pointing at pin 1
        cx, cy = (bx[0] + bx[1]) / 2, (bx[2] + bx[3]) / 2
        dx, dy = pin1[0] - cx, pin1[1] - cy
        n = math.hypot(dx, dy) or 1.0
        ux, uy = dx / n, dy / n
        tip = (pin1[0] + ux * 0.35, pin1[1] + uy * 0.35)
        size = 0.55
        base = (tip[0] + ux * size, tip[1] + uy * size)
        sh.poly([tip, (base[0] - uy * size * 0.5, base[1] + ux * size * 0.5),
                 (base[0] + uy * size * 0.5, base[1] - ux * size * 0.5)], True, "#c00000",
                0.05, fill="#c00000")
    # designator (and value), fitted into the body (font size = em; DejaVu Sans
    # Bold capitals / digits are about 0.76 em wide, regular 0.66 em)
    ib = p["ibox"]
    bw, bh = ib[1] - ib[0], ib[3] - ib[2]
    rot = -90 if bh > bw * 1.25 else 0
    along, across = (bh, bw) if rot else (bw, bh)
    along *= 0.92
    ref = p["ref"]
    h = min(TXT_MAX, across * 0.75, along / (0.76 * max(len(ref), 1)))
    h = max(h, TXT_MIN)
    cx, cy = (ib[0] + ib[1]) / 2, (ib[2] + ib[3]) / 2
    val = p["value"]
    hv = min(h * 0.62, along / (0.66 * max(len(val), 1))) if detail and val else 0
    show_v = hv >= TXT_MIN * 0.9 and across > (h + hv) * 1.15
    off = hv * 0.55 if show_v else 0.0
    if rot:
        sh.text(cx - off, cy, ref, h * sh.s, rot, weight="bold")
        if show_v:
            sh.text(cx + h * 0.55, cy, val, hv * sh.s, rot, color="#444")
    else:
        sh.text(cx, cy + off, ref, h * sh.s, 0, weight="bold")
        if show_v:
            sh.text(cx, cy - h * 0.55, val, hv * sh.s, 0, color="#444")


def board_frame(sh, outline, holes):
    if outline:
        sh.poly(outline, True, "#000", 0.5, fill="#ffffff")
    for x, y, r in holes:
        sh.o.append('<circle cx="%.3f" cy="%.3f" r="%.3f" fill="#fff" stroke="#000" '
                    'stroke-width="0.3"/>' % (sh.X(x), sh.Y(y), r * sh.s))


def title_block(o, sheet, n_sheets, subtitle, info):
    W, H = PAGE
    x0, y0 = W - MARGIN - 190, H - MARGIN - TB_H
    o.append('<rect x="%g" y="%g" width="190" height="%g" fill="#fff" stroke="#000" '
             'stroke-width="0.4"/>' % (x0, y0, TB_H))
    o.append('<line x1="%g" y1="%g" x2="%g" y2="%g" stroke="#000" stroke-width="0.25"/>' % (
        x0, y0 + 9, x0 + 190, y0 + 9))
    o.append('<text x="%g" y="%g" font-size="5" font-family="DejaVu Sans, sans-serif" '
             'font-weight="bold">%s</text>' % (x0 + 3, y0 + 6.6, esc(TITLE + " - assembly drawing")))
    o.append('<text x="%g" y="%g" font-size="3.6" font-family="DejaVu Sans, sans-serif">%s</text>'
             % (x0 + 3, y0 + 14, esc(subtitle)))
    o.append('<text x="%g" y="%g" font-size="2.8" font-family="DejaVu Sans, sans-serif" '
             'fill="#333">%s</text>' % (x0 + 3, y0 + 19.3, esc(info)))
    o.append('<text x="%g" y="%g" font-size="3.6" font-family="DejaVu Sans, sans-serif" '
             'text-anchor="end">sheet %d / %d</text>' % (x0 + 187, y0 + 6.6, sheet, n_sheets))


def frame(o):
    W, H = PAGE
    o.append('<rect x="%g" y="%g" width="%g" height="%g" fill="none" stroke="#000" '
             'stroke-width="0.5"/>' % (MARGIN / 2, MARGIN / 2, W - MARGIN, H - MARGIN))


def svg(o):
    W, H = PAGE
    return ('<svg xmlns="http://www.w3.org/2000/svg" width="%gmm" height="%gmm" '
            'viewBox="0 0 %g %g">\n<rect width="100%%" height="100%%" fill="#fff"/>\n' % (W, H, W, H)
            + "\n".join(o) + "\n</svg>\n")


def legend(o, x, y, mirror):
    items = [("#d4a017", "pin 1 (polarized parts), red triangle points at it"),
             ("#dcdcdc", "pads (through-hole pads on both sides)"),
             ("#eef2f7", "component body")]
    for k, (c, t) in enumerate(items):
        o.append('<rect x="%g" y="%g" width="4" height="2.6" fill="%s" stroke="#666" '
                 'stroke-width="0.2"/><text x="%g" y="%g" font-size="2.6" '
                 'font-family="DejaVu Sans, sans-serif">%s</text>' % (
                     x, y + k * 4, c, x + 5.5, y + k * 4 + 2.2, esc(t)))
    if mirror:
        o.append('<text x="%g" y="%g" font-size="3.2" font-weight="bold" fill="#c00000" '
                 'font-family="DejaVu Sans, sans-serif">VIEWED FROM BELOW (mirrored)</text>' % (
                     x, y + 14.5))


# ----------------------------------------------------------------- sheets
def board_box(outline, parts):
    pts = list(outline or []) + [(p["box"][i], p["box"][j]) for p in parts
                                 for i in (0, 1) for j in (2, 3)]
    return (min(q[0] for q in pts) - 1, max(q[0] for q in pts) + 1,
            min(q[1] for q in pts) - 1, max(q[1] for q in pts) + 1)


def side_sheet(parts, outline, holes, side, view, detail, sheet_no, n_sheets, subtitle,
               info, keymap=None):
    W, H = PAGE
    area = (MARGIN, MARGIN, W - MARGIN, H - MARGIN - TB_H - 3)
    sh = Sheet(view, side == "bottom", area)
    frame(sh.o)
    sh.o.append('<g clip-path="url(#c)">')
    sh.o.insert(0, '<defs><clipPath id="c"><rect x="%g" y="%g" width="%g" height="%g"/>'
                '</clipPath></defs>' % (area[0], area[1], area[2] - area[0], area[3] - area[1]))
    board_frame(sh, outline, holes)
    shown = []
    for p in parts:
        b = p["box"]
        on_side = p["side"] == side
        if not (b[0] < view[1] and b[1] > view[0] and b[2] < view[3] and b[3] > view[2]):
            continue
        if on_side:
            draw_part(sh, p, side, detail)
            shown.append(p["ref"])
        elif p["tht"]:                        # other side's through-hole pads
            for num, shp, L in p["pads"]:
                if L == "11":
                    pts, _ = pad_pts(shp)
                    sh.poly(pts, True, "#aaa", 0.1, fill="#eee")
    sh.o.append("</g>")
    legend(sh.o, MARGIN + 2, H - MARGIN - TB_H, side == "bottom")
    if keymap:
        keymap(sh.o)
    title_block(sh.o, sheet_no, n_sheets, subtitle, info)
    return svg(sh.o), shown


def keymap_fn(full, tile, outline, mirror):
    """small board outline with the tile shaded, next to the legend (mirrored
    like the sheet)."""
    def draw(o):
        W, H = PAGE
        km = Sheet(full, mirror, (W - MARGIN - 250, H - MARGIN - TB_H, W - MARGIN - 195,
                                 H - MARGIN - 1))
        if outline:
            km.poly(outline, True, "#000", 0.25, fill="#fff")
        x0, x1, y0, y1 = tile
        km.poly([(x0, y0), (x1, y0), (x1, y1), (x0, y1)], True, "#c00000", 0.3,
                fill="#c00000", extra=' fill-opacity="0.25"')
        o.extend(km.o)
    return draw


def parts_sheets(parts, where, info, first_no, n_sheets):
    rows = sorted(parts, key=lambda p: natural(p["ref"]))
    per_col, cols = 52, 2
    per = per_col * cols
    out = []
    W, H = PAGE
    for k in range(0, len(rows), per):
        o = []
        frame(o)
        chunk = rows[k:k + per]
        for c in range(cols):
            x = MARGIN + 2 + c * (W - 2 * MARGIN) / cols
            y = MARGIN + 6
            hdr = ("Ref", "Value", "Package", "LCSC", "Side", "Sheet")
            xs = (0, 16, 62, 110, 132, 147)
            for t, dx in zip(hdr, xs):
                o.append('<text x="%g" y="%g" font-size="2.8" font-weight="bold" '
                         'font-family="DejaVu Sans, sans-serif">%s</text>' % (x + dx, y, t))
            o.append('<line x1="%g" y1="%g" x2="%g" y2="%g" stroke="#000" stroke-width="0.25"/>' % (
                x, y + 1.2, x + 195, y + 1.2))
            for i, p in enumerate(chunk[c * per_col:(c + 1) * per_col]):
                yy = y + 5 + i * 4.55
                vals = (p["ref"], p["value"][:24], p["package"][:24], p["lcsc"], p["side"],
                        where.get(p["ref"], ""))
                for t, dx in zip(vals, xs):
                    o.append('<text x="%g" y="%g" font-size="2.6" '
                             'font-family="DejaVu Sans, sans-serif">%s</text>' % (x + dx, yy, esc(t)))
        sheet_no = first_no + len(out)
        title_block(o, sheet_no, n_sheets, "Parts list (%d parts)" % len(rows), info)
        out.append(svg(o))
    return out


def git_rev():
    try:
        r = subprocess.run(["git", "rev-parse", "--short", "HEAD"], cwd=HERE, capture_output=True,
                           text=True)
        dirty = subprocess.run(["git", "status", "--porcelain", "--", os.path.basename(PCB)],
                               cwd=HERE, capture_output=True, text=True).stdout.strip()
        return r.stdout.strip() + ("+" if dirty else "")
    except OSError:
        return "?"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--board", default=PCB)
    ap.add_argument("--out", default=os.path.join(HERE, "build", "fab"))
    ap.add_argument("--tiles", default="2x2", help="columns x rows of the enlarged TOP sheets")
    a = ap.parse_args()
    doc = json.load(open(a.board))
    parts, outline, holes = read_board(doc)
    full = board_box(outline, parts)
    tc, tr = (int(v) for v in a.tiles.lower().split("x"))
    ntop = sum(p["side"] == "top" for p in parts)
    nbot = len(parts) - ntop
    n_parts_sheets = -(-len(parts) // 104)
    n_sheets = 2 + 2 * tc * tr + n_parts_sheets
    bw, bh = full[1] - full[0], full[3] - full[2]
    info = "board %.1f x %.1f mm, 6 layers; %d parts (top %d, bottom %d); %s; rev %s" % (
        bw - 2, bh - 2, len(parts), ntop, nbot, datetime.date.today().isoformat(), git_rev())
    svgs, where = [], {}
    s, shown = side_sheet(parts, outline, holes, "top", full, False, 1, n_sheets,
                          "TOP side - %d parts (enlarged: sheets 3-%d)" % (ntop, 2 + tc * tr), info)
    svgs.append(s)
    s, shown = side_sheet(parts, outline, holes, "bottom", full, True, 2, n_sheets,
                          "BOTTOM side - %d parts, viewed from below (enlarged: sheets %d-%d)" % (
                              nbot, 3 + tc * tr, 2 + 2 * tc * tr), info)
    svgs.append(s)
    no = 3
    for side in ("top", "bottom"):
        for j in range(tr):                   # rows from the top of the board
            for i in range(tc):
                x0 = full[0] + bw * i / tc - (OVERLAP if i else 0)
                x1 = full[0] + bw * (i + 1) / tc + (OVERLAP if i < tc - 1 else 0)
                y1 = full[3] - bh * j / tr + (OVERLAP if j else 0)
                y0 = full[3] - bh * (j + 1) / tr - (OVERLAP if j < tr - 1 else 0)
                if side == "bottom":              # seen from below: columns run right to left
                    x0, x1 = full[0] + full[1] - x1, full[0] + full[1] - x0
                tile = (x0, x1, y0, y1)
                s, shown = side_sheet(parts, outline, holes, side, tile, True, no, n_sheets,
                                      "%s side, enlarged%s - tile %d of %d (row %d, column %d)" % (
                                          side.upper(), ", viewed from below" if side == "bottom"
                                          else "", (no - 3) % (tc * tr) + 1, tc * tr, j + 1, i + 1),
                                      info, keymap_fn(full, tile, outline, side == "bottom"))
                svgs.append(s)
                for r in shown:
                    where.setdefault(r, str(no))
                no += 1
    svgs += parts_sheets(parts, where, info, no, n_sheets)

    sd = os.path.join(a.out, "assembly")
    os.makedirs(sd, exist_ok=True)
    for f in os.listdir(sd):
        if f.endswith(".svg"):
            os.remove(os.path.join(sd, f))
    paths = []
    for k, s in enumerate(svgs):
        pth = os.path.join(sd, "sheet%02d.svg" % (k + 1))
        open(pth, "w").write(s)
        paths.append(pth)
    pdf = os.path.join(a.out, NAME + "_assembly.pdf")
    subprocess.run(["rsvg-convert", "-f", "pdf", "-o", pdf] + paths, check=True)
    print("%s: %d sheets (top, bottom, %d + %d enlarged tiles, %d parts list); %d parts" % (
        pdf, len(svgs), tc * tr, tc * tr, len(svgs) - 2 - 2 * tc * tr, len(parts)))
    return 0


if __name__ == "__main__":
    sys.exit(main())

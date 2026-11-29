#!/usr/bin/env python3
"""round_corners.py - replace the corners of routed tracks by tangent arcs.

Every bend of a TRACK polyline on a copper layer becomes an EasyEDA ARC (same
width, layer and net) tangent to both legs; the TRACK is split into its
straight pieces.  Per corner the radius is the largest of R_SIG (tracks below
0.25 mm) or R_WIDE, x 0.6, 0.35, 0.2, 0.1 mm that
  - fits the legs (an inner leg is shared half / half with the next corner, an
    end leg may be used up to END_KEEP from its end), and
  - keeps CLEAR from the copper of every other net and from unplated holes,
    exact geometry (pcbgeo.py), including the arcs already placed.
A corner is left square where other copper of the same net (a joining track,
a via, a pad) touches its vertex: the arc would cut that joint off.

  python3 round_corners.py [board.json]     (default usb_aio_board_pcb.json, in place)
"""
import json
import math
import os
import re
import sys

sys.dont_write_bytecode = True
import pcbgeo                                                 # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))
R_SIG, R_WIDE = 0.5, 1.0                  # mm, target radii
CLEAR = 0.152 + 0.005                     # mm, DRC clearance + margin
END_KEEP = 0.05                           # mm of an end leg kept straight
MIN_TURN = 5.0                            # degrees: smaller bends stay as they are


def f3(v):
    return ("%.4f" % v).rstrip("0").rstrip(".")


def E(x, y):                              # mm -> canvas units
    return pcbgeo.OX + x / pcbgeo.K, pcbgeo.OY - y / pcbgeo.K


class Ids:
    def __init__(self, doc):
        self.n = max([int(m) for s in doc["shape"] for m in re.findall(r"~gge(\d+)", s)] or [0])

    def __call__(self):
        self.n += 1
        return "gge%d" % self.n


def touches(cu, L, net, p, r, owner):
    """other copper of the same net (segment of another shape, via, pad) within r
    of p on layer L."""
    for key in pcbgeo.keys(L, p, p, r):
        for j in cu.sbk.get(key, ()):
            if not cu.alive[j]:
                continue
            L2, n2, a, b, h, ow = cu.segs[j]
            if n2 == net and ow != owner and pcbgeo.sd(p, a, b) - h < r:
                return True
        for j in cu.pbk.get(key, ()):
            L2, n2, shp, name = cu.pads[j]
            if n2 == net and pcbgeo.seg_pad_gap(p, p, r, shp) < 0:
                return True
    return False


def fillet(b, u, v, r):
    """corner b, unit directions u (in) and v (out), radius r -> tangent points,
    centre, left-turn flag, tangent length."""
    cosang = max(-1.0, min(1.0, u[0] * v[0] + u[1] * v[1]))
    th = math.acos(cosang)                       # turn angle
    t = r * math.tan(th / 2)
    p1 = (b[0] - u[0] * t, b[1] - u[1] * t)
    p2 = (b[0] + v[0] * t, b[1] + v[1] * t)
    left = u[0] * v[1] - u[1] * v[0] > 0
    s = 1 if left else -1
    c = (p1[0] - s * u[1] * r, p1[1] + s * u[0] * r)
    return p1, p2, c, left, t


def arc_pts(p1, p2, c, r, left):
    a1 = math.atan2(p1[1] - c[1], p1[0] - c[0])
    a2 = math.atan2(p2[1] - c[1], p2[0] - c[0])
    sw = a2 - a1
    if left and sw <= 0:
        sw += 2 * math.pi
    if not left and sw >= 0:
        sw -= 2 * math.pi
    n = max(1, int(math.ceil(abs(math.degrees(sw)) / pcbgeo.ARC_STEP)))
    return [(c[0] + r * math.cos(a1 + sw * k / n), c[1] + r * math.sin(a1 + sw * k / n))
            for k in range(n + 1)]


def round_doc(doc, nets=None):
    """round the corners of every copper TRACK (of nets, if given) in place.
    Returns (corners rounded, corners left square)."""
    segs, pads = pcbgeo.parse(doc)
    cu = pcbgeo.Copper(segs, pads)
    gid = Ids(doc)
    out, n_round, n_square = [], 0, 0
    for s in doc["shape"]:
        f = s.split("~")
        if f[0] != "TRACK" or f[2] not in pcbgeo.CU or not f[3] or (nets and f[3] not in nets):
            out.append(s)
            continue
        L, net, owner = f[2], f[3], f[5]
        w = float(f[1]) * pcbgeo.K
        h = w / 2
        v = pcbgeo.nums(f[4])
        pts = [pcbgeo.zb(v[i], v[i + 1]) for i in range(0, len(v) - 1, 2)]
        if len(pts) < 3:
            out.append(s)
            continue
        lens = [math.dist(a, b) for a, b in zip(pts, pts[1:])]
        dirs = [((b[0] - a[0]) / l, (b[1] - a[1]) / l) if l > 1e-9 else (1.0, 0.0)
                for a, b, l in zip(pts, pts[1:], lens)]
        rt = R_SIG if w < 0.25 else R_WIDE
        corners = {}                       # vertex index -> (p1, p2, arc points, r, left)
        cu.kill(owner)                     # this track's own copper is not an obstacle
        for k in range(1, len(pts) - 1):
            u, vv = dirs[k - 1], dirs[k]
            turn = math.degrees(math.acos(max(-1.0, min(1.0, u[0] * vv[0] + u[1] * vv[1]))))
            if turn < MIN_TURN or turn > 150:
                continue
            if touches(cu, L, net, pts[k], h + 0.01, owner):
                n_square += 1
                continue
            avail_in = lens[k - 1] * (0.5 if k - 1 > 0 else 1.0) - (END_KEEP if k - 1 == 0 else 0)
            avail_out = lens[k] * (0.5 if k < len(pts) - 2 else 1.0) - \
                (END_KEEP if k == len(pts) - 2 else 0)
            tmax = max(0.0, min(avail_in, avail_out))
            tan_h = math.tan(math.radians(turn) / 2)
            done = False
            for r in (rt, rt * 0.6, rt * 0.35, rt * 0.2, 0.1):
                r = min(r, tmax / tan_h)
                if r < 0.05:
                    break
                p1, p2, c, left, t = fillet(pts[k], u, vv, r)
                ap = arc_pts(p1, p2, c, r, left)
                if all(cu.gap(L, net, a, b, h) >= CLEAR for a, b in zip(ap, ap[1:])):
                    corners[k] = (p1, p2, ap, r, left)
                    done = True
                    break
            if done:
                n_round += 1
            else:
                n_square += 1
        # emit: straight pieces as TRACKs, corners as ARCs
        piece = [pts[0]]
        new_segs = []

        def flush(piece):
            if len(piece) >= 2 and any(math.dist(a, b) > 1e-6 for a, b in zip(piece, piece[1:])):
                g = gid()
                out.append("TRACK~%s~%s~%s~%s~%s~0" % (
                    f[1], L, net, " ".join("%s %s" % tuple(f3(c) for c in E(*p)) for p in piece), g))
                new_segs.extend((L, net, a, b, h, g) for a, b in zip(piece, piece[1:]))
        for k in range(1, len(pts)):
            if k in corners:
                p1, p2, ap, r, left = corners[k]
                piece.append(p1)
                flush(piece)
                g = gid()
                x1, y1 = E(*p1)
                x2, y2 = E(*p2)
                out.append("ARC~%s~%s~%s~M %s %s A %s %s 0 0 %d %s %s~~%s~0" % (
                    f[1], L, net, f3(x1), f3(y1), f3(r / pcbgeo.K), f3(r / pcbgeo.K),
                    0 if left else 1, f3(x2), f3(y2), g))     # pcbgeo.arc_geom: 0 = ccw
                new_segs.extend((L, net, a, b, h, g) for a, b in zip(ap, ap[1:]))
                piece = [p2]
            else:
                piece.append(pts[k])
        flush(piece)
        for sg in new_segs:
            cu.add(sg)
    doc["shape"] = out
    return n_round, n_square


def main():
    path = sys.argv[1] if len(sys.argv) > 1 else os.path.join(HERE, "usb_aio_board_pcb.json")
    doc = json.load(open(path))
    n_round, n_square = round_doc(doc)
    with open(path, "w") as fh:
        json.dump(doc, fh, ensure_ascii=False)
    print("corners rounded: %d, left square: %d" % (n_round, n_square))


if __name__ == "__main__":
    main()

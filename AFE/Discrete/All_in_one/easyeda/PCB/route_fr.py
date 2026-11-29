#!/usr/bin/env python3
"""route_fr.py - route everything but the critical pairs with FreeRouting.

Flow (usb_aio_board_pcb.json must hold the placed board with the critical
pairs routed, i.e. after gen_pcb.py + route_critical.py):

  1. EasyEDA (isolated headless instance, easyeda_cdp.py) exports the board as a
     Specctra DSN, exactly as Route -> Auto Router -> Export does: 6 copper
     layers, signal width / clearance / via of the DRC defaults, rails as a net
     class (W_RAIL, VIA_PWR), the critical nets "protected" (their copper is
     fixed and only an obstacle).
  2. The DSN is patched: Inner1 / Inner4 become GND planes (pins of GND drop a
     via to them), 45 degree routing only, rails on Top / Inner3 / Bottom,
     other signals on Top / Inner2 / Inner3 / Bottom.
  3. FreeRouting (FR_JAR, Java >= 25) routes it in batch mode -> SES.
  4. The SES wires and vias are added to the board as TRACK / VIA (protected
     critical copper is skipped, it is already there), every corner is
     replaced by a tangent arc (round_corners.py), the GND copper areas are
     poured on Inner1 / Inner4, and the result is written back.

  5. Still-open nets: grid-router cleanup (route_rest.py), then rip-up of
     nearby unlocked copper (ripup); WORK/board_preround.json is saved before
     rounding, so --resume can continue from it.

  python3 route_fr.py [--passes N] [--no-round] [--prefan] [--work DIR]
                      [--critical FILE] [--resume [--placement FILE]] [--import-ses]
                      -> usb_aio_board_pcb.json, WORK/route_fr_report.txt

Environment: FR_JAR (default build/freerouting/freerouting.jar), JAVA
(default the first java >= 25 found), EASYEDA (see easyeda_cdp.py).
"""
import argparse
import glob
import json
import os
import re
import subprocess
import sys
import time

sys.dont_write_bytecode = True
import easyeda_cdp                                            # noqa: E402
import pcbgeo                                                 # noqa: E402
import round_corners                                          # noqa: E402
import route_critical as R                                    # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))
BUILD = os.path.join(HERE, "build", "freerouting")
FR_JAR = os.environ.get("FR_JAR", os.path.join(BUILD, "freerouting.jar"))
RAIL = re.compile(r"^(\+|P3V3|P12V|12P0V|VADJ|P5V|3P3V)")
W_SIG, CLEAR = 0.16, 0.16                 # mm (DRC default 0.152 + margin)
W_RAIL = 0.41
VIA_SIG = (0.508, 0.254)
VIA_PWR = (0.61, 0.305)
GND_LAYERS = ("21", "24")
SIG_LAYERS = "1 22 23 2"
RAIL_LAYERS = "1 23 2"
COPPER = ("1", "21", "22", "23", "24", "2")


def java():
    for j in [os.environ.get("JAVA", "")] + sorted(glob.glob("/usr/lib/jvm/*/bin/java"), reverse=True):
        if j and os.path.exists(j):
            m = re.search(r'version "(\d+)', subprocess.run([j, "-version"], capture_output=True,
                                                            text=True).stderr)
            if m and int(m.group(1)) >= 25:
                return j
    raise SystemExit("FreeRouting needs Java >= 25 (set JAVA)")


# ----------------------------------------------------------------- s-expressions
def sexp(text):
    """Specctra s-expression -> nested lists of strings (quoted strings kept whole)."""
    tok = re.findall(r'"[^"]*"|\(|\)|[^\s()"]+', text)
    st = [[]]
    for t in tok:
        if t == "(":
            st.append([])
        elif t == ")":
            x = st.pop()
            st[-1].append(x)
        else:
            st[-1].append(t.strip('"'))
    return st[0]


def find(node, name):
    for x in node:
        if isinstance(x, list) and x and x[0] == name:
            yield x


def first(node, name):
    return next(find(node, name), None)


# ----------------------------------------------------------------- DSN
def dsn_config(b, keep):
    nets = sorted(n for n in b.netpads if n)
    return {"width": "%.3fmm" % W_SIG, "clearance": "%.3fmm" % CLEAR,
            "smdClearance": "%.3fmm" % CLEAR,
            "viaDiameter": "%.3fmm" % VIA_SIG[0], "viaHoleD": "%.3fmm" % VIA_SIG[1],
            "skipNets": " ".join(sorted(keep)),
            "routerLayers": [int(L) for L in COPPER],
            "netClass": [{"net": n, "width": "%.3fmm" % W_RAIL, "clearance": "%.3fmm" % CLEAR,
                          "viaHoleDiameter": "%.3fmm" % VIA_PWR[0],
                          "viaHoleD": "%.3fmm" % VIA_PWR[1]}
                         for n in nets if RAIL.match(n)]}


def patch_dsn(d):
    """GND planes on Inner1 / Inner4, 45 degree snapping, layer sets per class."""
    bnd = re.search(r"\(boundary\s*\(path signal 0 ([^)]*)\)", d).group(1).split()
    for L in GND_LAYERS:
        d, n = re.subn(r"\(layer %s(\s*)\(type signal\)" % L, r"(layer %s\1(type power)" % L, d)
        assert n == 1, "layer %s not found in the DSN" % L
    s0, p0 = d.find("(structure"), d.find("(placement")
    st = d[s0:p0]
    k = st.rstrip().rfind(")")
    add = "    (snap_angle fortyfive_degree)\n" + "".join(
        "    (plane GND (polygon %s 0 %s))\n" % (L, " ".join(bnd)) for L in GND_LAYERS)
    d = d[:s0] + st[:k] + add + st[k:] + d[p0:]
    # classes: rails (EasyEDA writes one class per net class entry) on 1 / 23 / 2,
    # the default class on the signal layers
    d = re.sub(r"(\(class (\S+) [^(]*\(circuit\s*)(\(use_via)",
               lambda m: m.group(1) + ("(use_layer %s)\n        " % (
                   RAIL_LAYERS if RAIL.match(m.group(2)) else SIG_LAYERS)) + m.group(3), d)
    return d


def pin_origin(d, doc):
    """DSN (0, 0) in canvas units: the first image pin is named after a PAD gId."""
    m = re.search(r"\(pin \S+ (\d+) (-?[\d.]+) (-?[\d.]+)", d)
    gid, x, y = "gge" + m.group(1), float(m.group(2)), float(m.group(3))
    for s in doc["shape"]:
        for t in s.split("#@$"):
            g = t.split("~")
            if g[0] == "PAD" and g[12] == gid:
                return float(g[2]) - x, float(g[3]) + y
    raise RuntimeError("pin %s not on the board" % gid)


# ----------------------------------------------------------------- SES import
def import_ses(ses, doc, origin, keep, b):
    """SES wires / vias -> TRACK / VIA shapes (canvas units).  Returns shapes,
    stats."""
    root = sexp(ses)[0]
    routes = first(root, "routes")
    res = first(routes, "resolution")
    div = float(res[2])                       # 'mil 1000': 1000 per DSN unit
    vdia = {}
    lib = first(routes, "library_out")
    for ps in find(lib or [], "padstack"):
        sh = first(ps, "shape")
        c = first(sh, "circle")
        vdia[ps[1]] = float(c[2]) / div
    ox, oy = origin
    out, nt, nv, offa = [], 0, 0, 0
    wires = []
    net_out = first(routes, "network_out")
    for net in find(net_out or [], "net"):
        name = net[1]
        if name in keep:
            continue
        for w in find(net, "wire"):
            if first(w, "type") and first(w, "type")[1] == "protect":
                continue
            p = first(w, "path")
            L, wd = p[1], float(p[2]) / div
            v = [float(t) / div for t in p[3:]]
            pts = [(ox + v[i], oy - v[i + 1]) for i in range(0, len(v) - 1, 2)]
            for a, c in zip(pts, pts[1:]):
                dx, dy = abs(c[0] - a[0]), abs(c[1] - a[1])
                if min(dx, dy) > 1e-3 and abs(dx - dy) > 1e-3:
                    offa += 1
            wires.append((name, L, wd, pts))
        for v in find(net, "via"):
            if first(v, "type") and first(v, "type")[1] == "protect":
                continue
            x, y = ox + float(v[2]) / div, oy - float(v[3]) / div
            dia = vdia.get(v[1], VIA_SIG[0] / 0.254)
            hole = (VIA_PWR[1] if dia * 0.254 > VIA_SIG[0] + 0.01 else VIA_SIG[1]) / 0.254 / 2
            out.append("VIA~%s~%s~%s~%s~%s~%s~0" % (R.f3(x), R.f3(y), R.f3(dia), name,
                                                  R.f3(hole), b.gid()))
            nv += 1
    for name, L, wd, pts in chain(wires):
        out.append("TRACK~%s~%s~%s~%s~%s~0" % (
            R.f3(wd), L, name, " ".join("%s %s" % (R.f3(x), R.f3(y)) for x, y in pts), b.gid()))
        nt += 1
    return out, dict(tracks=nt, vias=nv, off_angle=offa, wires=len(wires))


def chain(wires):
    """[(net, L, width, [p0, p1, ...])] -> the same copper with the pieces of a
    net / layer / width joined into polylines wherever exactly two ends meet
    (FreeRouting writes one wire per segment; corners can only be rounded
    inside a polyline).  Junctions of three or more stay vertices of their own."""
    def k(p):
        return (round(p[0], 3), round(p[1], 3))
    groups = {}
    for net, L, w, pts in wires:
        groups.setdefault((net, L, w), []).append(pts)
    out = []
    for (net, L, w), polys in groups.items():
        ends = {}
        for i, pts in enumerate(polys):
            ends.setdefault(k(pts[0]), []).append((i, 0))
            ends.setdefault(k(pts[-1]), []).append((i, 1))
        used = [False] * len(polys)

        def walk(i, rev):
            pts = list(reversed(polys[i])) if rev else list(polys[i])
            used[i] = True
            while True:
                nb = [e for e in ends[k(pts[-1])] if not used[e[0]]]
                if len(ends[k(pts[-1])]) != 2 or not nb:
                    return pts
                j, side = nb[0]
                nxt = polys[j] if side == 0 else list(reversed(polys[j]))
                used[j] = True
                pts += nxt[1:]
        # start at ends that are not 2-way joints, then whatever is left (loops)
        for i, pts in enumerate(polys):
            for side in (0, 1):
                if not used[i] and len(ends[k(pts[0 if side == 0 else -1])]) != 2:
                    out.append((net, L, w, walk(i, side == 1)))
        for i in range(len(polys)):
            if not used[i]:
                out.append((net, L, w, walk(i, False)))
    return out


def drop_violations(doc, gids, clear=0.152):
    """remove imported shapes (gIds in gids) narrower than clear (FreeRouting's
    neck-down) or closer than clear to copper of another net or to a hole,
    exactly (pcbgeo); repeated until none is left.
    The cleanup stage re-routes what they connected.  Returns the count."""
    dropped = 0
    while True:
        segs, pads = pcbgeo.parse(doc)
        cu = pcbgeo.Copper(segs, pads)
        bad = set()
        for L, n, a, c, h, ow in segs:
            if ow in gids and ow not in bad and (2 * h < clear - 1e-4 or      # necked down
                                                 cu.gap(L, n, a, c, h) < clear - 1e-4):
                bad.add(ow)
        if not bad:
            return dropped
        dropped += len(bad)
        doc["shape"] = [s for s in doc["shape"] if s.split("~")[5 if s.startswith("TRACK") else 6]
                        not in bad or not s.startswith(("TRACK", "VIA"))]
        gids -= bad


def planes(b, gid):
    path = "M " + " L ".join("%s %s" % tuple(R.f3(v) for v in R.E(x, y)) for x, y in b.outline) + " Z"
    return ["COPPERAREA~1~%s~GND~%s~%s~solid~%s~spoke~none~~0~~~1~1~1~0~0" % (
        L, path, R.f3(0.3 * R.MM), gid()) for L in GND_LAYERS]


def prefan(doc, keep):
    """route_rest.py's fine-pitch fanout (escape lanes, dog-bones, stubs) and GND
    vias, added to doc.  FreeRouting gets this copper as fixed wiring, so it
    starts from the vias instead of between the pins.  Returns report lines."""
    import route_rest
    b = R.Board(doc, keep)
    R.MARGIN = route_rest.MARGIN
    rs = route_rest.Rest(b)
    nf = rs.fanout(keep)
    n_ok, fail = rs.gnd_vias()
    route_rest.set_via(VIA_SIG)
    doc["shape"] = doc["shape"] + b.new
    return ["prefan: %d dog-bones / stubs, %d GND vias, %d GND pads without one" % (
        nf, n_ok, len(fail))]


def cleanup(doc, rep, limit=4_000_000, rail_w=None, first=(), quiet=False):
    """connect what FreeRouting left open with route_rest.py's grid router (A*,
    0 / 45 / 90 degrees, exact clearance check): per incomplete net the piece
    with most pads is the tree, every other piece is joined to it (rails at
    rail_w, default 0.254 mm).  Returns the still incomplete nets."""
    import route_rest as RR
    bad = pcbgeo.incomplete(doc)
    if not bad:
        return {}
    comps, segs, pads = pcbgeo.components(doc)
    nets = {n for n in comps}
    b = R.Board(doc, nets)                      # all copper stays, as obstacles
    R.MARGIN = RR.MARGIN
    rs = RR.Rest(b)
    lidx = {L: k for k, L in enumerate(R.LAYERS)}

    def cells_of(g):
        c = set()
        for k in g["segs"]:
            L, n, a, e, h, ow = segs[k]
            if L in lidx:
                mask, box = R.rast_capsule(a, e, h)
                c |= R.mask_cells(mask, box, lidx[L])
        return c
    byname = {"%s.%s" % (p["ref"], p["num"]): p for p in b.pads.values()}
    n_ok = 0
    first = list(first)
    for net in sorted(bad, key=lambda n: (first.index(n) if n in first else len(first),
                                          n == "GND", n)):
        if net == "GND":
            continue                            # GND: planes (prefan vias)
        gs = sorted((g for g in comps[net] if g["pads"]), key=lambda g: -len(g["pads"]))
        tree = set()
        for name in gs[0]["pads"]:
            if name in byname:
                tree |= rs.cells(byname[name])
        tree |= cells_of(gs[0])
        rs.rt.tree[net] = tree
        for g in gs[1:]:
            cc = cells_of(g)
            for name in g["pads"]:
                if name in byname:
                    p = byname[name]
                    rs.esc[(p["ref"], p["num"])] = rs.esc.get((p["ref"], p["num"]), set()) | cc
        rail = bool(RAIL.match(net))
        lays = (RR.TOP, RR.BOT, RR.IN2, RR.IN3)
        left = rs.route_net(net, (rail_w or RR.W_RAIL_MIN) if rail else W_SIG, lays,
                            {RR.TOP: 1.0, RR.BOT: 1.15, RR.IN2: 1.1 if not rail else 2.0,
                             RR.IN3: 2.0 if not rail else 1.0},
                            VIA_PWR if rail else VIA_SIG, win_margin=None, limit=limit)
        n_ok += not left
    RR.set_via(VIA_SIG)
    doc["shape"] = doc["shape"] + b.new
    still = pcbgeo.incomplete(doc)
    if not quiet:
        rep.append("cleanup (grid router): %d nets open after FreeRouting, %d closed, %d still open" % (
            len(bad), len(bad) - len(still), len(still)))
    return still


def _gid(s):
    return s.split("~")[5 if s.startswith("TRACK") else 6]


def _rippable(s, keep):
    """FreeRouting / cleanup copper (not locked, not critical, not GND)."""
    f = s.split("~")
    if f[0] == "TRACK":
        return f[3] not in keep and f[3] != "GND" and f[6] != "1"
    if f[0] == "VIA":
        return f[4] not in keep and f[4] != "GND" and f[7] != "1"
    return False


def drop_floating(doc, keep):
    """remove rippable copper pieces that connect no pad (left over after a
    rip-up).  Returns the count of shapes removed."""
    comps, segs, pads = pcbgeo.components(doc)
    dead = set()
    for n, gs in comps.items():
        for g in gs:
            if not g["pads"] and not g["plane"]:
                dead |= {segs[k][5] for k in g["segs"]}
    before = len(doc["shape"])
    doc["shape"] = [s for s in doc["shape"] if not (s.startswith(("TRACK", "VIA")) and
                                                    _gid(s) in dead and _rippable(s, keep))]
    return before - len(doc["shape"])


RIP_TRIES = ([("stub", 0.9, None)] +
             [("line", 0.5, L) for L in ("2", "23", "22", "1")] + [("end", 0.8, None)] +
             [("stub", 1.4, None)] +
             [("line", 1.0, L) for L in ("2", "23", "22", "1")] + [("end", 1.3, None)] +
             [("line", 1.6, L) for L in ("2", "23", "22", "1")])


def stub_ends(gs, segs, pads):
    """track ends of the open net's pieces that touch nothing (degree 1, not a
    via, not on a pad): where a pin escape stopped without its via."""
    deg = {}
    for g in gs:
        for k in g["segs"]:
            L, n, a, c, h, ow = segs[k]
            if a == c:
                continue
            for q in (a, c):
                key = (round(q[0], 3), round(q[1], 3))
                deg[key] = deg.get(key, 0) + 1
    vias = {(round(segs[k][2][0], 3), round(segs[k][2][1], 3)) for g in gs for k in g["segs"]
            if segs[k][2] == segs[k][3]}
    names = {nm for g in gs for nm in g["pads"]}
    shapes = [shp for (L, n, shp, nm) in pads if nm in names]
    return [q for q, d in deg.items() if d == 1 and q not in vias and
            all(pcbgeo.seg_pad_gap(q, q, 0.0, shp) > 0 for shp in shapes)]


def ripup(doc, rep, keep, tries=RIP_TRIES):
    """rip-up and retry for what cleanup() left open: for an open net, the gap
    between its largest piece and the nearest other piece is either a straight
    corridor ("line": the rippable copper of other nets in it on one layer, plus
    vias), disks around both ends of that gap ("end", every layer), or disks
    around the free ends of the pieces' tracks ("stub", every layer: a pin
    escape that found no room for its via).  That copper is removed, the open
    net is routed first, then the ripped nets again.  A try is kept only when
    fewer nets are open afterwards.  Returns the nets still open."""
    still = pcbgeo.incomplete(doc)
    for net in sorted(still):
        if net not in still or net == "GND":    # GND: closed by the planes
            continue
        done = False
        for mode, w, L in tries:
            comps, segs, pads = pcbgeo.components(doc)
            gs = sorted((g for g in comps[net] if g["pads"]), key=lambda g: -len(g["pads"]))
            if len(gs) < 2:
                done = True
                break

            def pts(g):
                p = [segs[k][2] for k in g["segs"]] + [segs[k][3] for k in g["segs"]]
                for (L2, n2, shp, name) in pads:
                    if name in g["pads"]:
                        a, b, h = pcbgeo.shape_box(shp)
                        p.append(((a[0] + b[0]) / 2, (a[1] + b[1]) / 2))
                return p
            pt = pts(gs[0])
            best = None
            for g in gs[1:]:
                for q in pts(g):
                    for p in pt:
                        d = (p[0] - q[0]) ** 2 + (p[1] - q[1]) ** 2
                        if best is None or d < best[0]:
                            best = (d, p, q)
            _, A, B = best
            if mode == "stub":                # free ends of the pieces' tracks
                cen = stub_ends(gs, segs, pads)
                if not cen:
                    continue
            else:
                cen = [A, B]
            hit = set()
            for (L2, n2, a, c, h, ow) in segs:
                if n2 != net and (min(pcbgeo.ss(a, c, q, q) for q in cen) - h < w
                                  if mode in ("end", "stub") else
                                  (L2 == L or a == c) and pcbgeo.ss(a, c, A, B) - h < w):
                    hit.add(ow)
            trial = dict(doc)
            trial["shape"] = [s for s in doc["shape"]
                              if not (s.startswith(("TRACK", "VIA")) and _gid(s) in hit
                                      and _rippable(s, keep))]
            nrip = len(doc["shape"]) - len(trial["shape"])
            if not nrip:
                continue
            left = cleanup(trial, [], limit=8_000_000, first=(net,), quiet=True)
            if len(left) < len(still):
                cleanup(trial, [], limit=20_000_000, rail_w=W_SIG, quiet=True)
                drop_floating(trial, keep)
                left = pcbgeo.incomplete(trial)
            if len(left) < len(still):
                rep.append("rip-up: %s, %s, %d shapes ripped, %d -> %d nets open" % (
                    net, ("corridor %.1f mm on layer %s" % (2 * w, L)) if mode == "line" else
                    ("all layers within %.1f mm of the open end" % w),
                    nrip, len(still), len(left)))
                print(rep[-1], flush=True)
                doc["shape"] = trial["shape"]
                still = left
                done = net not in still
            if done or net not in still:
                break
    return still


def swap_critical(doc, crit, keep):
    """replace the copper of the critical nets that differ in crit (same
    placement) by crit's, with new gIds; the result must be clear of the other
    copper (checked exactly), else SystemExit."""
    def net(s):
        f = s.split("~")
        return f[3] if f[0] in ("TRACK", "ARC") else f[4] if f[0] == "VIA" else None

    def cu(d):
        out = {}
        for s in d["shape"]:
            n = net(s)
            if n in keep:
                f = s.split("~")
                out.setdefault(n, set()).add(f[2] + f[4] if f[0] == "TRACK" else s[:60])
        return out
    old, new = cu(doc), cu(crit)
    ch = {n for n in keep if old.get(n) != new.get(n)}
    if not ch:
        return "critical pairs: unchanged"
    ids = round_corners.Ids(doc)
    add = []
    for s in crit["shape"]:
        if s.startswith(("TRACK", "VIA")) and net(s) in ch:
            f = s.split("~")
            f[5 if f[0] == "TRACK" else 6] = ids()
            add.append("~".join(f))
    doc["shape"] = [s for s in doc["shape"] if not (s.startswith(("TRACK", "VIA", "ARC"))
                                                    and net(s) in ch)] + add
    gids = {_gid(s) for s in add}
    segs, pads = pcbgeo.parse(doc)
    cu_ = pcbgeo.Copper(segs, pads)
    bad = sum(1 for L, n, p, q, h, ow in segs if ow in gids and cu_.gap(L, n, p, q, h) < 0.152)
    if bad:
        raise SystemExit("--critical: %d segments too close to other copper" % bad)
    return "critical pairs taken from --critical: %s" % " ".join(sorted(ch))


def merge_placement(pre, placed, keep, rep):
    """the routed copper of pre (a finished board) on the parts of placed (the
    same design after a placement nudge in gen_pcb.py).  Copper on the old pads
    of moved parts and copper too close to their new pads is removed (critical
    copper must stay clear, else SystemExit); moved GND pads get a new via.
    Returns the merged doc; cleanup() / ripup() re-route what is open."""
    cu_layers = set(COPPER)

    def is_cu(s):
        f = s.split("~")
        return (f[0] == "VIA" or (f[0] in ("TRACK", "ARC") and f[2] in cu_layers and f[3]))

    def lib_pads(doc):
        out = {}
        for s in doc["shape"]:
            if s.startswith("LIB~"):
                sub = s.split("#@$")
                ref = [t.split("~")[10] for t in sub if t.startswith("TEXT~P~")][0]
                out[ref] = sorted(t.split("~")[2:4] + [t.split("~")[8]] for t in sub
                                  if t.startswith("PAD~"))
        return out
    po, pn = lib_pads(pre), lib_pads(placed)
    moved = sorted(r for r in pn if pn[r] != po.get(r))
    doc = dict(placed)
    doc["shape"] = [s for s in placed["shape"] if not is_cu(s) and
                    not s.startswith("COPPERAREA")] + [s for s in pre["shape"] if is_cu(s)]
    segs_o, pads_o = pcbgeo.parse(pre)
    old = [(L, n, shp) for L, n, shp, name in pads_o if name.split(".")[0] in moved]
    segs, pads = pcbgeo.parse(doc)
    new = [(L, n, shp) for L, n, shp, name in pads if name.split(".")[0] in moved]
    bad = set()
    for L, n, a, c, h, ow in segs:
        for L2, n2, shp in old:                 # on an old pad of its net
            if L2 == L and n2 == n and pcbgeo.seg_pad_gap(a, c, h, shp) <= 0.01:
                bad.add(ow)
        for L2, n2, shp in new:                 # too close to a new pad
            if L2 == L and n2 != n and pcbgeo.seg_pad_gap(a, c, h, shp) < 0.152:
                bad.add(ow)
    crit = [s for s in doc["shape"] if is_cu(s) and _gid(s) in bad and
            (s.split("~")[3] if s.startswith(("TRACK", "ARC")) else s.split("~")[4]) in keep]
    if crit:
        raise SystemExit("--placement: critical copper on / near the moved pads: %d shapes"
                         % len(crit))
    doc["shape"] = [s for s in doc["shape"] if not (is_cu(s) and _gid(s) in bad)]
    # GND vias for the moved parts' GND pads (route_rest.py's stub + via)
    import route_rest
    b = R.Board(doc, set(pcbgeo.components(doc)[0]))
    R.MARGIN = route_rest.MARGIN
    rs = route_rest.Rest(b)
    b.netpads["GND"] = [p for p in b.netpads.get("GND", []) if p["ref"] in moved]
    ng, fail = rs.gnd_vias() if b.netpads["GND"] else (0, [])
    route_rest.set_via(VIA_SIG)
    doc["shape"] = doc["shape"] + b.new
    rep.append("placement from --placement: moved %s; %d copper shapes removed there, "
               "%d GND vias%s" % (" ".join(moved) or "nothing", len(bad), ng,
                                  ", GND pads without via: %d" % len(fail) if fail else ""))
    return doc


# ----------------------------------------------------------------- main
def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--passes", type=int, default=40)
    ap.add_argument("--timeout", type=int, default=7200, help="s for FreeRouting")
    ap.add_argument("--board", default=R.PCB)
    ap.add_argument("--no-round", action="store_true")
    ap.add_argument("--prefan", action="store_true",
                    help="fine-pitch fanout + GND vias by route_rest.py first (locked)")
    ap.add_argument("--work", default=BUILD, help="directory for DSN / SES / log")
    ap.add_argument("--stop-after", choices=("dsn",), help="only write the DSN")
    ap.add_argument("--critical", metavar="FILE",
                    help="take the critical pairs' copper from FILE (route_critical.py output "
                         "of the same placement, e.g. after re-tuning) before importing")
    ap.add_argument("--resume", action="store_true",
                    help="continue from WORK/board_preround.json (a finished run): rip-up "
                         "of what is still open, then round, planes, write --board")
    ap.add_argument("--placement", metavar="FILE",
                    help="with --resume: put the routed copper on the placement of FILE "
                         "(gen_pcb.py output after a NUDGE) and re-route what that opens")
    ap.add_argument("--import-ses", action="store_true",
                    help="skip export / FreeRouting: import WORK/board.ses (from WORK/board.dsn)")
    a = ap.parse_args()
    t0 = time.time()
    os.makedirs(a.work, exist_ok=True)
    if not os.path.exists(FR_JAR) and not (a.import_ses or a.resume):
        raise SystemExit("FreeRouting jar not found: %s (set FR_JAR)" % FR_JAR)
    doc = json.load(open(os.path.join(a.work, "board_preround.json") if a.resume else a.board))
    b = R.Board(json.loads(json.dumps(doc)))
    keep = {"DP", "DM"}
    for base in R.PAIRS:
        keep |= set(R.pair_nets(b, base))
    rep = []
    if a.critical:
        rep.append(swap_critical(doc, json.load(open(a.critical)), keep))
        b = R.Board(json.loads(json.dumps(doc)))          # ids after the swapped copper
    if a.prefan and not a.import_ses:
        rep += prefan(doc, keep)
        with open(a.board, "w") as fh:
            json.dump(doc, fh, ensure_ascii=False)
        print("\n".join(rep), flush=True)
        b = R.Board(json.loads(json.dumps(doc)))       # ids after the prefan copper
    dsn, ses = os.path.join(a.work, "board.dsn"), os.path.join(a.work, "board.ses")
    log = os.path.join(a.work, "freerouting.log")
    if a.resume:
        rep.append("resumed from %s" % os.path.join(a.work, "board_preround.json"))
        if a.placement:
            doc = merge_placement(doc, json.load(open(a.placement)), keep, rep)
            b = R.Board(json.loads(json.dumps(doc)))
            still = cleanup(doc, rep)
            if still:
                still = cleanup(doc, rep, limit=20_000_000, rail_w=W_SIG)
        still = pcbgeo.incomplete(doc)
        still.pop("GND", None)
        if still:
            still = ripup(doc, rep, keep)
        if not os.path.exists(log) and os.path.exists(os.path.join(a.work, "fr.log")):
            log = os.path.join(a.work, "fr.log")
        complete(a, doc, still, keep, b, rep, t0, log)
        return 0
    if a.import_ses:
        d = open(dsn).read()
        if not os.path.exists(log) and os.path.exists(os.path.join(a.work, "fr.log")):
            log = os.path.join(a.work, "fr.log")
    else:
        d = export_route(a, b, keep, dsn, ses, log, t0)
        if d is None:
            return 0
    finish(a, doc, d, ses, log, keep, b, rep, t0)
    return 0


def export_route(a, b, keep, dsn, ses, log, t0):
    """steps 1-3: DSN export + patch, FreeRouting.  None after --stop-after dsn."""
    ws = easyeda_cdp.connect()
    easyeda_cdp.load(ws, a.board)
    d = patch_dsn(easyeda_cdp.export_dsn(ws, dsn_config(b, keep)))
    open(dsn, "w").write(d)
    if a.stop_after == "dsn":
        return None
    if os.path.exists(ses):
        os.remove(ses)
    print("DSN: %d bytes (%.0f s)" % (len(d), time.time() - t0), flush=True)

    # 3: FreeRouting
    cmd = [java(), "-Djava.awt.headless=true", "-jar", FR_JAR, "-de", dsn, "-do", ses,
           "--router.fanout.enabled=false", "--router.optimizer.enabled=false",
           "--router.automatic_neckdown=false",
           "--router.autorouter.max_passes=%d" % a.passes, "--router.max_threads=2",
           "--gui.enabled=false"]
    with open(log, "w") as fh:
        subprocess.run(cmd, stdout=fh, stderr=subprocess.STDOUT, timeout=a.timeout)
    if not os.path.exists(ses):
        raise SystemExit("FreeRouting wrote no SES, see %s" % log)
    print("FreeRouting done (%.0f s)" % (time.time() - t0), flush=True)
    return d


def finish(a, doc, d, ses, log, keep, b, rep, t0):
    """step 4: import, drop violations, cleanup, round, planes, report."""
    shapes, st = import_ses(open(ses).read(), doc, pin_origin(d, doc), keep, b)
    doc["shape"] = [s for s in doc["shape"] if not s.startswith("COPPERAREA")] + shapes
    rep.append("FreeRouting: %d wires -> %d tracks, %d vias, %d segments off 0/45/90" % (
        st["wires"], st["tracks"], st["vias"], st["off_angle"]))
    gids = {sh.split("~")[5 if sh.startswith("TRACK") else 6] for sh in shapes}
    nd = drop_violations(doc, gids)
    rep.append("FreeRouting copper under 0.152 mm wide or closer than that to another net, "
               "removed: %d shapes" % nd)
    still = cleanup(doc, rep)
    if still:                       # long connections: a second pass, 5x the search
        still = cleanup(doc, rep, limit=20_000_000, rail_w=W_SIG)   # rails necked to 0.16
    if still:
        still = ripup(doc, rep, keep)
    complete(a, doc, still, keep, b, rep, t0, log)


def complete(a, doc, still, keep, b, rep, t0, log):
    """floating copper, open list, pre-round copy, round, planes, write, report."""
    nfl = drop_floating(doc, keep)
    if nfl:
        rep.append("floating copper removed: %d shapes" % nfl)
    for n in sorted(still):
        rep.append("  open: %s  %s" % (n, " | ".join(",".join(sorted(g)[:4]) + ("..." if len(g) > 4 else "")
                                                for g in still[n])))
    with open(os.path.join(a.work, "board_preround.json"), "w") as fh:
        json.dump(doc, fh, ensure_ascii=False)          # for rip-up / hand fixes
    if not a.no_round:
        n_r, n_s = round_corners.round_doc(doc)
        rep.append("corners rounded: %d, left square (joints): %d" % (n_r, n_s))
    doc["shape"] += planes(b, round_corners.Ids(doc))       # ids after all new copper
    with open(a.board, "w") as fh:
        json.dump(doc, fh, ensure_ascii=False)
    fl = open(log).read() if os.path.exists(log) else ""
    m = re.findall(r"completed[^\n]*?(\d+) unrouted", fl)
    rep.append("FreeRouting log: %s" % (("last pass %s unrouted" % m[-1]) if m else "see " + log))
    rep.append("%.0f s" % (time.time() - t0))
    out = HERE if os.path.abspath(a.board) == os.path.abspath(R.PCB) else a.work
    open(os.path.join(out, "route_fr_report.txt"), "w").write("\n".join(rep) + "\n")
    print("\n".join(rep))


if __name__ == "__main__":
    sys.exit(main())

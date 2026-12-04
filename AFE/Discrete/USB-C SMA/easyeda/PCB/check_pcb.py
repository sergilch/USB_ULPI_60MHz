#!/usr/bin/env python3
"""check_pcb.py - independent checks of usbc_sma_pcb.json (re-reads the document,
not the generator's data), with the exact geometry of
../../../All_in_one/easyeda/PCB/pcbgeo.py:

  - every pin of ../netlist.csv is a pad of its part on the same net; no pad
    carries a net the netlist does not give it
  - every track / via is on a net and >= CLR from copper of other nets on its
    layer (pads included; vias count on every layer)
  - every non-GND net is one connected piece; GND pieces are joined by the GND
    pours on all four layers (EasyEDA's DRC after the pour is the final word)
  - all copper inside the outline, >= 0.25 mm from it, except the plug and SMA
    pads (edge connectors: their pads reach the edge by design)
  - USB 2.0 and SuperSpeed pairs: P / N length difference <= 0.01 mm (lengths.txt,
    measured by gen_pcb.py on the rounded tracks)
  - tracks with rounded corners: ARC shapes count as copper (pcbgeo)
Prints CHECK PASSED / CHECK FAILED: n.
"""
import csv
import json
import math
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.dont_write_bytecode = True
sys.path.insert(0, os.path.join(HERE, "..", "..", "..", "All_in_one", "easyeda", "PCB"))
import pcbgeo  # noqa: E402

CLR = 0.127
EDGE = 0.25


def main():
    doc = json.load(open(sys.argv[1] if len(sys.argv) > 1 else os.path.join(HERE, "usbc_sma_pcb.json")))
    err = []
    segs, pads = pcbgeo.parse(doc)
    # outline
    for s in doc["shape"]:
        f = s.split("~")
        if f[0] == "TRACK" and f[2] == "10":
            v = pcbgeo.nums(f[4])
            pts = [pcbgeo.zb(v[i], v[i + 1]) for i in range(0, len(v) - 1, 2)]
    x0, x1 = min(p[0] for p in pts), max(p[0] for p in pts)
    y0, y1 = min(p[1] for p in pts), max(p[1] for p in pts)
    # netlist <-> pads
    want = {}
    with open(os.path.join(HERE, "..", "netlist.csv")) as f:
        for r in csv.DictReader(f):
            want[(r["ref"], r["pin"])] = r["net"]
    have = {}
    for L, n, shp, name in pads:
        ref, _, pin = name.partition(".")
        have.setdefault((ref, pin), set()).add(n)
    for k, n in want.items():
        if k not in have:
            err.append("netlist pin %s.%s: no pad" % k)
        elif have[k] != {n}:
            err.append("pad %s.%s: nets %s, netlist %s" % (k[0], k[1], sorted(have[k]), n))
    for k, ns in have.items():
        if k not in want and ns - {""}:
            err.append("pad %s.%s on %s: not in the netlist" % (k[0], k[1], sorted(ns)))
    # clearance
    cu = pcbgeo.Copper(segs, pads)
    worst = 9.0
    for i, (L, n, a, b, h, ow) in enumerate(segs):
        if not n:
            err.append("copper without net at %.2f, %.2f" % a)
            continue
        g = cu.gap(L, n, a, b, h, skip_owner=ow)
        worst = min(worst, g)
        if g < CLR - 1e-6:
            err.append("clearance %.3f mm on layer %s, net %s at (%.2f, %.2f)-(%.2f, %.2f)" % (g, L, n, *a, *b))
        for p in (a, b):
            e = min(p[0] - x0, x1 - p[0], p[1] - y0, y1 - p[1]) - h
            if e < EDGE:
                err.append("net %s %.3f mm from the outline at (%.2f, %.2f)" % (n, e, *p))
    # pads vs pads of other nets (same layer)
    for i, (L, n, shp, name) in enumerate(pads):
        a, b, r = pcbgeo.shape_box(shp)
        for j in range(i + 1, len(pads)):
            L2, n2, shp2, name2 = pads[j]
            if L2 != L or n2 == n or name.split(".")[0] == name2.split(".")[0] and n == "" :
                continue
            c, d, r2 = pcbgeo.shape_box(shp2)
            if c[0] - r2 > b[0] + r + 1 or a[0] - r > d[0] + r2 + 1 or c[1] - r2 > b[1] + r + 1 or a[1] - r > d[1] + r2 + 1:
                continue
            if shp2[0] == "cap":
                g = pcbgeo.seg_pad_gap(shp2[1], shp2[2], shp2[3], shp)
            elif shp[0] == "cap":
                g = pcbgeo.seg_pad_gap(shp[1], shp[2], shp[3], shp2)
            else:
                g = min(pcbgeo.seg_pad_gap(p, q, 0, shp) for p, q in zip(shp2[1], shp2[1][1:] + shp2[1][:1]))
            if g < CLR - 1e-6:
                err.append("pads %s / %s (layer %s): %.3f mm" % (name, name2, L, g))
    # connectivity: GND pours on every copper layer join the GND pieces
    comps, _, _ = pcbgeo.components(doc, plane_nets={"GND": ("1", "2", "21", "22")})
    for n, gs in comps.items():
        withp = [g for g in gs if g["pads"]]
        if n != "GND" and len(withp) > 1:
            err.append("net %s in %d pieces: %s" % (n, len(withp), [sorted(g["pads"]) for g in withp]))
        for g in gs:
            if n != "GND" and not g["pads"]:
                err.append("net %s: copper not connected to any pad" % n)
    single = [n for n, gs in comps.items() if n != "GND" and sum(len(g["pads"]) for g in gs) < 2]
    if single:
        err.append("nets with one pad only: %s" % single)
    # lengths
    for line in open(os.path.join(HERE, "lengths.txt")).read().splitlines()[2:]:
        if abs(float(line.split()[-1])) > 0.01:
            err.append("length mismatch: " + line)
    for e in err[:60]:
        print("ERROR", e)
    print("segments %d, pads %d, smallest track/via clearance %.3f mm" % (len(segs), len(pads), worst))
    print("CHECK PASSED" if not err else "CHECK FAILED: %d" % len(err))
    return 1 if err else 0


if __name__ == "__main__":
    raise SystemExit(main())

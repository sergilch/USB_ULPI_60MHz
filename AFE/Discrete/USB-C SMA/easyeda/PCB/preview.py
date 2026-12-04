#!/usr/bin/env python3
"""preview.py - SVG / PNG preview of usbc_sma_pcb.json (outline, copper per layer,
pads, vias, silkscreen), from the document itself.

  python3 preview.py [board.json] [layers]   -> preview.svg, preview.png (rsvg-convert)
  layers: any of top, bot, l3 (default all, top drawn last)
"""
import json
import os
import re
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
K, OX, OY = 0.254, 4000.0, 3600.0
COL = {"2": "#3d6bd8", "22": "#8a5cc2", "1": "#d84a3d", "3": "#e8e8e8", "10": "#ffd700"}
PADCOL = {"1": "#e07a3a", "2": "#4f8fe0", "11": "#c9a227"}


def X(v):
    return (float(v) - OX) * K


def Y(v):
    return (float(v) - OY) * K                      # SVG y down = EasyEDA y down


def nums(s):
    return [float(t) for t in re.findall(r"-?\d+(?:\.\d+)?(?:e-?\d+)?", s)]


def svg_arc(path):
    """EasyEDA 'M x y A rx ry rot large sweep x y' (canvas units) -> the same arc in preview mm"""
    v = nums(path)
    return "M %.4f %.4f A %.4f %.4f 0 %d %d %.4f %.4f" % (X(v[0]), Y(v[1]), v[2] * K, v[3] * K, int(v[5]),
                                                         int(v[6]), X(v[7]), Y(v[8]))


def main():
    doc = json.load(open(sys.argv[1] if len(sys.argv) > 1 else os.path.join(HERE, "usbc_sma_pcb.json")))
    want = {"top": "1", "bot": "2", "l3": "22"}
    show = [want[a] for a in sys.argv[2:]] if len(sys.argv) > 2 else ["2", "22", "1"]
    out = {L: [] for L in ("2", "22", "1", "3", "10", "pad", "via")}
    for s in doc["shape"]:
        for t in (s.split("#@$") if s.startswith("LIB~") else [s]):
            f = t.split("~")
            if f[0] == "TRACK" and f[2] in out:
                v = nums(f[4])
                p = " ".join("%.3f,%.3f" % (X(v[i]), Y(v[i + 1])) for i in range(0, len(v) - 1, 2))
                out[f[2]].append("<polyline points='%s' fill='none' stroke='%s' stroke-width='%.3f' "
                                 "stroke-linecap='round' stroke-linejoin='round' opacity='0.85'/>"
                                 % (p, COL[f[2]], max(0.08, float(f[1]) * K)))
            elif f[0] == "ARC" and f[2] in out and f[2] != "10":
                out[f[2]].append("<path d='%s' fill='none' stroke='%s' stroke-width='%.3f' stroke-linecap='round' "
                                 "opacity='0.85'/>" % (svg_arc(f[4]), COL[f[2]], max(0.08, float(f[1]) * K)))
            elif f[0] == "PAD" and (f[6] in show or f[6] == "11"):
                if f[10].strip():
                    v = nums(f[10])
                    p = " ".join("%.3f,%.3f" % (X(v[i]), Y(v[i + 1])) for i in range(0, len(v) - 1, 2))
                    out["pad"].append("<polygon points='%s' fill='%s' opacity='0.9'/>" % (p, PADCOL[f[6]]))
                else:
                    out["pad"].append("<circle cx='%.3f' cy='%.3f' r='%.3f' fill='%s'/>"
                                      % (X(f[2]), Y(f[3]), float(f[4]) * K / 2, PADCOL[f[6]]))
                if f[6] == "11":
                    out["pad"].append("<circle cx='%.3f' cy='%.3f' r='%.3f' fill='#111'/>"
                                      % (X(f[2]), Y(f[3]), float(f[9]) * K))
            elif f[0] == "VIA":
                c = "#888" if f[4] == "GND" else "#fff"
                out["via"].append("<circle cx='%.3f' cy='%.3f' r='%.3f' fill='%s'/><circle cx='%.3f' cy='%.3f' "
                                  "r='%.3f' fill='#111'/>" % (X(f[1]), Y(f[2]), float(f[3]) * K / 2, c,
                                                              X(f[1]), Y(f[2]), float(f[5]) * K))
            elif f[0] == "TEXT" and f[7] in ("3",) and f[12] != "none":
                out["3"].append("<text x='%.3f' y='%.3f' font-size='%.3f' fill='#eee' font-family='sans-serif'>%s"
                                "</text>" % (X(f[2]), Y(f[3]), float(f[9]) * K, f[10].replace("&", "&amp;")
                                             .replace("<", "&lt;").replace(">", "&gt;")))
    body = []
    for L in [L for L in ("2", "22", "1") if L in show]:
        body += out[L]
    body += out["pad"] + out["via"] + out["10"] + out["3"]
    svg = ("<svg xmlns='http://www.w3.org/2000/svg' viewBox='-14 -58 82 66' width='1640' height='1320'>"
           "<rect x='-14' y='-58' width='82' height='66' fill='#1b2a1b'/>%s</svg>" % "".join(body))
    open(os.path.join(HERE, "preview.svg"), "w").write(svg)
    subprocess.run(["rsvg-convert", os.path.join(HERE, "preview.svg"), "-o", os.path.join(HERE, "preview.png")],
                   check=True)


if __name__ == "__main__":
    main()

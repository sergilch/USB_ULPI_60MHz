#!/usr/bin/env python3
"""gen_spacer.py - EasyEDA Std PCB of the SMA spacer (see ../../README.md, Board thickness).

One U-shaped piece, 0.8 mm FR-4, 2 layers, that lies under the fixture's bottom
along the three SMA edges: it makes the 0.8 mm fixture 1.6 mm thick where the
SMA legs straddle the edge.  Its outline is the fixture's bottom solder-mask
opening (gen_pcb.py: SPACER_W, SP_X0), in the fixture's coordinates, so the two
drawings lie on top of each other.  Copper: solid GND on both sides, joined by
a 1.5 mm grid of vias; no solder mask (both sides are soldered: top to the
fixture's bottom, bottom to the SMA legs), no parts.

  python3 gen_spacer.py   -> spacer_pcb.json
"""
import json
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.dont_write_bytecode = True
sys.path.insert(0, HERE)
import gen_pcb as P  # noqa: E402

X0, X1 = P.SP_X0, P.W - 0.3            # as the fixture's mask opening
Y0, Y1 = 0.3, P.H - 0.3
S = P.SPACER_W
# U, open to the west (the plug side), counter-clockwise
OUTLINE = [(X0, Y0), (X1, Y0), (X1, Y1), (X0, Y1), (X0, Y1 - S + 0.3), (X1 - S + 0.3, Y1 - S + 0.3),
           (X1 - S + 0.3, S), (X0, S)]


def inside(x, y, m):
    south = X0 + m <= x <= X1 - m and Y0 + m <= y <= S - m
    north = X0 + m <= x <= X1 - m and Y1 - S + 0.3 + m <= y <= Y1 - m
    east = X1 - S + 0.3 + m <= x <= X1 - m and Y0 + m <= y <= Y1 - m
    return south or north or east


def main():
    E, f3, gid = P.E, P.f3, P.gid
    shapes = []
    ring = OUTLINE + OUTLINE[:1]
    shapes.append("TRACK~1~10~~%s~%s~0" % (" ".join("%s %s" % tuple(f3(v) for v in E(x, y)) for x, y in ring), gid()))
    path = "M " + " L ".join("%s %s" % tuple(f3(v) for v in E(x, y)) for x, y in OUTLINE) + " Z"
    for L in ("1", "2"):                                  # copper, inset 0.3 mm from the edge by the pour
        shapes.append("COPPERAREA~1~%s~GND~%s~%s~solid~%s~direct~none~~0~~~1~1~1~0~0" % (L, path, f3(0.3 * P.MM),
                                                                                         gid()))
    for L in ("7", "8"):                                  # no solder mask on either side
        shapes.append("SOLIDREGION~%s~~%s~solid~%s~~~~0" % (L, path, gid()))
    n = 0
    for i in range(0, 80):
        for j in range(0, 80):
            x, y = X0 + 0.9 + 1.5 * i, Y0 + 0.9 + 1.5 * j
            if inside(x, y, 0.8):
                ex, ey = E(x, y)
                shapes.append("VIA~%s~%s~%s~GND~%s~%s~0" % (f3(ex), f3(ey), f3(P.VIA_D * P.MM),
                                                           f3(P.VIA_HOLE / 2 * P.MM), gid()))
                n += 1
    shapes.append(P.text(X0 + 8.0, Y0 + 2.4, "SMA SPACER 0.8 MM - FOR USBC-SMA REV 0.1", 0.8, "3"))
    layers = ["1~TopLayer~#FF0000~true~true~true~", "2~BottomLayer~#0000FF~true~false~true~",
              "3~TopSilkLayer~#FFCC00~true~false~true~", "4~BottomSilkLayer~#66CC33~true~false~true~",
              "5~TopPasteMaskLayer~#808080~true~false~true~", "6~BottomPasteMaskLayer~#800000~true~false~true~",
              "7~TopSolderMaskLayer~#800080~true~false~true~0.3", "8~BottomSolderMaskLayer~#AA00FF~true~false~true~0.3",
              "10~BoardOutLine~#FF00FF~true~false~true~", "11~Multi-Layer~#C0C0C0~true~false~true~",
              "12~Document~#FFFFFF~true~false~true~"]
    oxs, oys = E(0, 0)
    doc = {"head": {"docType": "3", "editorVersion": "6.5.61", "newgId": True, "c_para": {}, "x": f3(oxs),
                    "y": f3(oys), "hasIdFlag": True, "importFlag": 0, "transformList": ""},
           "canvas": "CA~1000~1000~#000000~yes~#FFFFFF~3.937~1000~1000~line~0.5~mm~0.1~45~visible~0.5~%s~%s~0~yes"
                     % (f3(oxs), f3(oys)),
           "shape": shapes, "layers": layers,
           "BBox": {"x": f3(E(-5, 0)[0]), "y": f3(E(0, P.H + 5)[1]), "width": f3((P.W + 10) * P.MM),
                    "height": f3((P.H + 10) * P.MM)},
           "preference": {"hideFootprints": "", "hideNets": ""},
           "DRCRULE": {"Default": {"trackWidth": round(0.15 * P.MM, 4), "clearance": round(P.CLR * P.MM, 4),
                                   "viaHoleDiameter": round(P.VIA_D * P.MM, 4),
                                   "viaHoleD": round(P.VIA_HOLE * P.MM, 4)},
                       "isRealtime": True, "checkObjectToCopperarea": True, "showDRCRangeLine": True},
           "netColors": {}}
    with open(os.path.join(HERE, "spacer_pcb.json"), "w") as f:
        json.dump(doc, f)
    print("spacer: U %.1f x %.1f mm, arms %.1f mm, %d GND vias" % (X1 - X0, Y1 - Y0, S - 0.3, n))


if __name__ == "__main__":
    main()

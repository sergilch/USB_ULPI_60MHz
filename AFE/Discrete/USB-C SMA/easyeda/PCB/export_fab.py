#!/usr/bin/env python3
"""export_fab.py - manufacturing files for usbc_sma_pcb.json, made by EasyEDA Std itself.

Same flow as ../../../All_in_one/easyeda/PCB/export_fab.py, whose functions it
uses (isolated headless EasyEDA instance of easyeda_cdp.py, never the user's own
session):
  1. check_pcb.py; stop on CHECK FAILED
  2. open the board in EasyEDA, pour every copper area (Shift+B), EasyEDA's DRC;
     any DRC error stops the export
  3. Generate Gerber (the zip is caught in the page); EasyEDA's order note left out
  4. independent check of the files: every layer present and complete, the GND
     areas filled on all four layers, the drill hits equal to the board's vias
     and plated holes, the outline 52 x 54 mm
  5. BOM and pick-and-place (JLC format) without the DNP parts R3-R6

  python3 export_fab.py [--out DIR]   -> DIR/usbc_sma_gerber.zip, _bom.csv, _cpl.csv,
                                         fab_report.txt   (DIR default build/fab)
  python3 export_fab.py --spacer      -> DIR/usbc_sma_spacer_gerber.zip, spacer_report.txt
                                         (spacer_pcb.json: 2 layers, no parts, no BOM)
Tell the fab: 4 layers, 0.8 mm, GTL / G1 (GND) / G2 (GND + low-speed) / GBL;
controlled impedance 50 ohm on L1 over L2 (see ../../README.md, PCB).
"""
import argparse
import io
import json
import os
import subprocess
import sys
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.dont_write_bytecode = True
sys.path.insert(0, os.path.join(HERE, "..", "..", "..", "All_in_one", "easyeda", "PCB"))
sys.path.insert(1, os.path.dirname(HERE))
import easyeda_cdp  # noqa: E402
import export_fab as X  # noqa: E402   (the all-in-one board's module)
import usbc_sma_parts as P  # noqa: E402

NAME = "usbc_sma"
X.LAYERS = {
    "Gerber_TopLayer.GTL": "plane", "Gerber_InnerLayer1.G1": "plane",
    "Gerber_InnerLayer2.G2": "plane", "Gerber_BottomLayer.GBL": "plane",
    "Gerber_TopSolderMaskLayer.GTS": "mask", "Gerber_BottomSolderMaskLayer.GBS": "mask",
    "Gerber_TopPasteMaskLayer.GTP": "paste",
    "Gerber_TopSilkscreenLayer.GTO": "silk", "Gerber_BottomSilkscreenLayer.GBO": "silk",
    "Gerber_BoardOutlineLayer.GKO": "outline",
    "Drill_PTH_Through.DRL": "drill", "Drill_PTH_Through_Via.DRL": "drill",
}
DROP = ("Gerber_DocumentLayer.GDL", "How-to-order-PCB.txt")
SPACER_LAYERS = {
    "Gerber_TopLayer.GTL": "plane", "Gerber_BottomLayer.GBL": "plane",
    "Gerber_TopSolderMaskLayer.GTS": "mask", "Gerber_BottomSolderMaskLayer.GBS": "mask",
    "Gerber_TopSilkscreenLayer.GTO": "silk", "Gerber_BoardOutlineLayer.GKO": "outline",
    "Drill_PTH_Through.DRL": "drill", "Drill_PTH_Through_Via.DRL": "drill",
}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=os.path.join(HERE, "build", "fab"))
    ap.add_argument("--spacer", action="store_true", help="the spacer board (spacer_pcb.json)")
    a = ap.parse_args()
    if a.spacer:
        return spacer(a)
    board = os.path.join(HERE, "usbc_sma_pcb.json")
    os.makedirs(a.out, exist_ok=True)
    doc = json.load(open(board))
    rep = ["board: %s" % board]
    r = subprocess.run([sys.executable, os.path.join(HERE, "check_pcb.py"), board], capture_output=True, text=True)
    last = (r.stdout.strip().splitlines() or ["?"])[-1]
    rep.append("check_pcb.py: %s" % last)
    print(rep[-1], flush=True)
    if "PASSED" not in last:
        print(r.stdout[-3000:])
        raise SystemExit("check_pcb.py failed")

    ws = easyeda_cdp.connect()
    easyeda_cdp.load(ws, board, settle=15)
    easyeda_cdp.pour(ws, settle=40)
    drc = easyeda_cdp.drc_full(ws, timeout_s=600)
    rep.append("EasyEDA DRC: %s" % (", ".join("%s %d" % (k, v) for k, v in drc.items() if k != "__total")
                                    or "no errors"))
    print(rep[-1], flush=True)
    if drc.get("__total"):
        raise SystemExit("EasyEDA DRC reports errors: %s" % drc)

    name, data = X.gerber_zip(ws)
    files = {}
    with zipfile.ZipFile(io.BytesIO(data)) as z:
        for n in z.namelist():
            files[n] = z.read(n)
    rep.append("EasyEDA wrote %s: %d files" % (name, len(files)))
    # no unplated holes on this board: EasyEDA writes no NPTH drill file, so the
    # shared check gets an empty but complete one (0 hits = the board's 0)
    chk = dict(files)
    if X.board_counts(doc)[2] == 0:
        chk.setdefault("Drill_NPTH_Through.DRL", b"M48\nM30\n")
    err = X.verify(chk, doc, rep)
    for n in ("Gerber_TopLayer.GTL", "Gerber_InnerLayer2.G2", "Gerber_BottomLayer.GBL"):
        if n in files:
            rep.append("%s: %d filled regions" % (n, X.gerber_info(files[n].decode("latin-1"))["regions"]))
    zpath = os.path.join(a.out, NAME + "_gerber.zip")
    with zipfile.ZipFile(zpath, "w", zipfile.ZIP_DEFLATED) as z:
        for n in sorted(files):
            if n not in DROP:
                z.writestr(n, files[n])
    rep.append("%s: %s" % (os.path.basename(zpath), " ".join(sorted(n for n in files if n not in DROP))))

    dnp = set(P.DNP)
    bom, nb = X.bom_csv(doc, dnp)
    open(os.path.join(a.out, NAME + "_bom.csv"), "w").write(bom)
    pp = X.pick_place(ws)
    open(os.path.join(a.out, NAME + "_cpl.csv"), "w").write(X.cpl_csv(pp, dnp))
    nparts = len(X.libs(doc))
    rep.append("BOM: %d lines, %d parts; pick and place: %d parts; DNP left out of both: %s"
               % (nb, nparts - len(dnp), len(pp) - len(dnp), ", ".join(sorted(dnp, key=X.natural))))
    if len(pp) != nparts:
        err.append("pick and place has %d parts, the board %d" % (len(pp), nparts))
    rep += ["ERROR " + e for e in err]
    rep.append("FAB FILES OK" if not err else "FAB FILES FAILED: %d" % len(err))
    open(os.path.join(a.out, "fab_report.txt"), "w").write("\n".join(rep) + "\n")
    print("\n".join(rep[1:]))
    return 1 if err else 0


def spacer(a):
    board = os.path.join(HERE, "spacer_pcb.json")
    os.makedirs(a.out, exist_ok=True)
    doc = json.load(open(board))
    rep = ["board: %s" % board]
    ws = easyeda_cdp.connect()
    easyeda_cdp.load(ws, board, settle=10)
    easyeda_cdp.pour(ws, settle=20)
    drc = easyeda_cdp.drc_full(ws, timeout_s=300)
    rep.append("EasyEDA DRC: %s" % (", ".join("%s %d" % (k, v) for k, v in drc.items() if k != "__total")
                                    or "no errors"))
    if drc.get("__total"):
        raise SystemExit("EasyEDA DRC reports errors: %s" % drc)
    name, data = X.gerber_zip(ws)
    with zipfile.ZipFile(io.BytesIO(data)) as z:
        files = {n: z.read(n) for n in z.namelist()}
    X.LAYERS = SPACER_LAYERS
    chk = dict(files)
    chk.setdefault("Drill_NPTH_Through.DRL", b"M48\nM30\n")
    err = X.verify(chk, doc, rep)
    for n in ("Gerber_TopLayer.GTL", "Gerber_BottomLayer.GBL"):
        rep.append("%s: %d filled regions" % (n, X.gerber_info(files[n].decode("latin-1"))["regions"]))
    for n in ("Gerber_TopSolderMaskLayer.GTS", "Gerber_BottomSolderMaskLayer.GBS"):
        if X.gerber_info(files[n].decode("latin-1"))["regions"] == 0:
            err.append("%s: no mask opening" % n)
    zpath = os.path.join(a.out, NAME + "_spacer_gerber.zip")
    with zipfile.ZipFile(zpath, "w", zipfile.ZIP_DEFLATED) as z:
        for n in sorted(files):
            if n not in DROP:
                z.writestr(n, files[n])
    rep += ["ERROR " + e for e in err]
    rep.append("SPACER FILES OK" if not err else "SPACER FILES FAILED: %d" % len(err))
    open(os.path.join(a.out, "spacer_report.txt"), "w").write("\n".join(rep) + "\n")
    print("\n".join(rep[1:]))
    return 1 if err else 0


if __name__ == "__main__":
    sys.exit(main())

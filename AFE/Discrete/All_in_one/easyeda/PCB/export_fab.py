#!/usr/bin/env python3
"""export_fab.py - manufacturing files for usb_aio_board_pcb.json.

The Gerber / drill files are made by EasyEDA Std itself (the isolated headless
instance of easyeda_cdp.py, never the user's own session), exactly what
Fabrication -> PCB Fabrication File (Gerber) -> Generate Gerber writes:

  1. check_pcb.py on the board (placement, copper clearance, designators);
     stop on CHECK FAILED unless --no-check
  2. the board is opened in EasyEDA, every copper area is poured (Shift+B: the
     GND planes on Inner1 / Inner4 are only filled then), and EasyEDA's DRC runs;
     any DRC error stops the export unless --allow-drc (the report lists them)
  3. Generate Gerber; the zip is caught in the page (saveAsFile is replaced for
     this call) instead of a save dialog
  4. the zip is repacked for the fab: the Document layer (ZedBoard outline /
     FMC area, reference only) and EasyEDA's order note are left out
  5. the files are checked independently: every expected layer present and
     complete (format, units, M02 / M30), the outline 159.0 x 130.0 mm, the
     drill hit counts equal to the board's vias, plated pads and holes, the GND
     planes filled (regions on Inner1 / Inner4)
  6. BOM (JLC format: Comment, Designator, Footprint, LCSC Part #) from the
     footprints' attributes, pick and place (Designator, Mid X, Mid Y, Layer,
     Rotation; EasyEDA's own centroids, same origin as the Gerbers)

  python3 export_fab.py [--board FILE] [--out DIR] [--no-check] [--allow-drc]
      -> DIR/usb_aio_board_gerber.zip, usb_aio_board_bom.csv,
         usb_aio_board_cpl.csv, fab_report.txt   (DIR default build/fab)

Layer stack the fab must be told (6 layers, top to bottom): GTL Top, G1 Inner1
(GND plane), G2 Inner2 (signals), G3 Inner3 (rails), G4 Inner4 (GND plane), GBL
Bottom.  See README.md, *Manufacturing files*.
"""
import argparse
import base64
import csv
import io
import json
import os
import re
import subprocess
import sys
import time
import zipfile

sys.dont_write_bytecode = True
import easyeda_cdp                                            # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))
PCB = os.path.join(HERE, "usb_aio_board_pcb.json")
NAME = "usb_aio_board"
K = 0.254

DROP = ("Gerber_DocumentLayer.GDL", "How-to-order-PCB.txt")
LAYERS = {                       # file: what it must hold
    "Gerber_TopLayer.GTL": "copper", "Gerber_InnerLayer1.G1": "plane",
    "Gerber_InnerLayer2.G2": "copper", "Gerber_InnerLayer3.G3": "copper",
    "Gerber_InnerLayer4.G4": "plane", "Gerber_BottomLayer.GBL": "copper",
    "Gerber_TopSolderMaskLayer.GTS": "mask", "Gerber_BottomSolderMaskLayer.GBS": "mask",
    "Gerber_TopPasteMaskLayer.GTP": "paste", "Gerber_BottomPasteMaskLayer.GBP": "paste",
    "Gerber_TopSilkscreenLayer.GTO": "silk", "Gerber_BottomSilkscreenLayer.GBO": "silk",
    "Gerber_BoardOutlineLayer.GKO": "outline",
    "Drill_PTH_Through.DRL": "drill", "Drill_PTH_Through_Via.DRL": "drill",
    "Drill_NPTH_Through.DRL": "drill",
}

# replaces saveAsFile (the editor's download) by a collector; blobs -> base64
CATCH = """(function(){window.__saved=[];if(!window.__origSave)window.__origSave=saveAsFile;
saveAsFile=window.saveAsFile=function(d,name,opt){
  var p=(typeof d==='string'&&opt&&opt.isURL)?fetch(d).then(function(r){return r.blob()}):
        Promise.resolve(typeof d==='string'?new Blob([d]):d);
  p.then(function(b){var fr=new FileReader();fr.onload=function(){
    window.__saved.push({name:name,data:fr.result.split(',')[1]})};fr.readAsDataURL(b)})};
return 1})()"""
RESTORE = "(function(){if(window.__origSave)saveAsFile=window.saveAsFile=window.__origSave;return 1})()"
GENERATE = """(function(){$('#dlgGenerateGerber').dialog('open');
var b=$('#dlgGenerateGerber').parent().find('.l-btn').filter(function(){
  return $(this).text().trim()==='Generate Gerber'});
if(!b.length)return 'no button';b.click();return 'ok'})()"""


# ----------------------------------------------------------------- EasyEDA
def gerber_zip(ws, timeout_s=600):
    ws.ev(CATCH)
    try:
        r = ws.ev(GENERATE)
        if r != "ok":
            raise RuntimeError("Generate Gerber: %s" % r)
        t0 = time.time()
        while time.time() - t0 < timeout_s:
            time.sleep(2)
            if ws.ev("window.__saved.length"):
                name = ws.ev("window.__saved[0].name")
                return name, base64.b64decode(ws.ev("window.__saved[0].data"))
        raise RuntimeError("Generate Gerber: no file after %d s" % timeout_s)
    finally:
        ws.ev(RESTORE)
        ws.ev("$('#dlgGenerateGerber').dialog('close');1")


def pick_place(ws):
    """EasyEDA's centroids (mm, canvas origin = the Gerbers' origin)."""
    r = easyeda_cdp.command(ws, "pcb_generates_pick_and_place_file", [])
    if not r or r.startswith("E ") or r in ("NOBOARDOUTLINE", "CANVASORIGINANOMALY"):
        raise RuntimeError("pick and place: %s" % r)
    return json.loads(r)


# ----------------------------------------------------------------- the board
def board_counts(doc):
    """vias, plated through pads (with a hole), unplated holes; outline box (mm)."""
    vias = pth = npth = 0
    box = None
    for s in doc["shape"]:
        f = s.split("~")
        if f[0] == "VIA":
            vias += 1
        elif f[0] == "HOLE":
            npth += 1
        elif f[0] == "TRACK" and f[2] == "10":
            v = [float(t) for t in f[4].split()]
            xs = [(x - 4000) * K for x in v[0::2]]
            ys = [(3600 - y) * K for y in v[1::2]]
            box = (min(xs), max(xs), min(ys), max(ys))
        for t in s.split("#@$")[1:] if f[0] == "LIB" else ([s] if f[0] == "PAD" else []):
            g = t.split("~")
            if g[0] == "PAD" and g[6] == "11" and float(g[9] or 0) > 0:
                if len(g) > 15 and g[15] == "N":
                    npth += 1                       # unplated pad
                else:
                    pth += 1
            elif g[0] == "HOLE":
                npth += 1
    return vias, pth, npth, box


def libs(doc):
    """[(ref, value, package, lcsc, side)] of every footprint."""
    out = []
    for s in doc["shape"]:
        if not s.startswith("LIB~"):
            continue
        sub = s.split("#@$")
        head = sub[0].split("~")
        attr = head[3].split("`")
        a = dict(zip(attr[0::2], attr[1::2]))
        ref = [t.split("~")[10] for t in sub[1:] if t.startswith("TEXT~P~")][0]
        out.append((ref, a.get("Value", ""), a.get("package", ""), a.get("Supplier Part", ""),
                    "bottom" if head[7:8] == ["2"] else "top"))
    return out


def natural(ref):
    m = re.match(r"([A-Za-z_]+)(\d*)", ref)
    return (m.group(1), int(m.group(2) or 0)) if m else (ref, 0)


def dnp_refs():
    """designators marked DNP in the schematic BOM (not placed by the assembler)."""
    import export_assembly
    return {r for r, v in export_assembly.sch_bom(export_assembly.SCH_BOM).items()
            if not v["fitted"]}


def bom_csv(doc, dnp=()):
    groups = {}
    for ref, val, pkg, lcsc, side in libs(doc):
        if ref in dnp:
            continue
        groups.setdefault((val, pkg, lcsc), []).append(ref)
    rows = sorted(groups.items(), key=lambda kv: natural(sorted(kv[1], key=natural)[0]))
    buf = io.StringIO()
    w = csv.writer(buf)
    w.writerow(["Comment", "Designator", "Footprint", "LCSC Part #", "Quantity"])
    for (val, pkg, lcsc), refs in rows:
        refs.sort(key=natural)
        w.writerow([val, ",".join(refs), pkg, lcsc, len(refs)])
    return buf.getvalue(), len(rows)


def cpl_csv(pp, dnp=()):
    buf = io.StringIO()
    w = csv.writer(buf)
    w.writerow(["Designator", "Mid X", "Mid Y", "Layer", "Rotation"])
    for p in sorted((p for p in pp if p["pre"] not in dnp), key=lambda p: natural(p["pre"])):
        w.writerow([p["pre"], p["centroidX"], p["centroidY"],
                    "Top" if p["TB"] == "T" else "Bottom", p["rotation"]])
    return buf.getvalue()


# ----------------------------------------------------------------- checks
def gerber_info(text):
    """format / unit / end / flashes / regions / coordinate box (mm)."""
    fs = re.search(r"%FSLAX(\d)(\d)Y(\d)(\d)\*%", text)
    dec = int(fs.group(2)) if fs else 5
    xs, ys = [], []
    for m in re.finditer(r"X(-?\d+)Y(-?\d+)D0[123]\*", text):
        xs.append(int(m.group(1)) / 10 ** dec)
        ys.append(int(m.group(2)) / 10 ** dec)
    return dict(fs=bool(fs), mm="%MOMM*%" in text, end=text.rstrip().endswith("M02*"),
                flashes=len(re.findall(r"D03\*", text)), regions=text.count("G36*"),
                box=(min(xs), max(xs), min(ys), max(ys)) if xs else None)


def drill_hits(text):
    # a hit is XnYn; a routed slot (oval hole, e.g. USB-C shield tabs) is
    # XnYnG85XnYn and counts as one hole
    n = r"X-?\d+(?:\.\d+)?Y-?\d+(?:\.\d+)?"
    return len(re.findall(r"^%s(?:G85%s)?\s*$" % (n, n), text, re.M)), \
        text.rstrip().endswith("M30")


def verify(files, doc, rep):
    err = []
    for name, kind in LAYERS.items():
        if name not in files:
            err.append("missing %s" % name)
            continue
        t = files[name].decode("latin-1")
        if kind == "drill":
            continue
        g = gerber_info(t)
        if not (g["fs"] and g["mm"] and g["end"]):
            err.append("%s: format / unit / M02 missing" % name)
        if kind == "plane" and g["regions"] == 0:
            err.append("%s: no filled region (GND plane not poured)" % name)
        if kind == "copper" and g["flashes"] + g["regions"] == 0 and "Inner" not in name:
            err.append("%s: no pads" % name)
    vias, pth, npth, box = board_counts(doc)
    hv, ev = drill_hits(files.get("Drill_PTH_Through_Via.DRL", b"").decode("latin-1"))
    hp, ep = drill_hits(files.get("Drill_PTH_Through.DRL", b"").decode("latin-1"))
    hn, en = drill_hits(files.get("Drill_NPTH_Through.DRL", b"").decode("latin-1"))
    rep.append("drills: vias %d (board %d), plated holes incl. vias %d (board %d + %d), "
               "unplated %d (board %d)" % (hv, vias, hp, pth, vias, hn, npth))
    # EasyEDA's Drill_PTH_Through.DRL holds every plated hole, the vias included;
    # Drill_PTH_Through_Via.DRL repeats the vias alone (for fabs that want them apart)
    for what, a, b in (("via", hv, vias), ("plated", hp, pth + vias), ("unplated", hn, npth)):
        if a != b:
            err.append("%s drill hits %d, board %d" % (what, a, b))
    if not (ev and ep and en):
        err.append("drill file without M30")
    ob = gerber_info(files.get("Gerber_BoardOutlineLayer.GKO", b"").decode("latin-1"))["box"]
    if ob and box:
        rep.append("outline: %.2f x %.2f mm (x %.2f..%.2f, y %.2f..%.2f)" % (
            ob[1] - ob[0], ob[3] - ob[2], *ob))
        if max(abs(ob[i] - box[i]) for i in range(4)) > 0.01:
            err.append("outline box %s differs from the board's %s" % (ob, box))
    else:
        err.append("no board outline")
    for name in ("Gerber_InnerLayer1.G1", "Gerber_InnerLayer4.G4"):
        if name in files:
            rep.append("%s: %d filled regions" % (name, gerber_info(files[name].decode("latin-1"))["regions"]))
    return err


# ----------------------------------------------------------------- main
def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--board", default=PCB)
    ap.add_argument("--out", default=os.path.join(HERE, "build", "fab"))
    ap.add_argument("--no-check", action="store_true", help="skip check_pcb.py")
    ap.add_argument("--allow-drc", action="store_true", help="export despite EasyEDA DRC errors")
    ap.add_argument("--pour-settle", type=int, default=90, help="s to wait for the pour")
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    doc = json.load(open(a.board))
    rep = ["board: %s" % os.path.abspath(a.board)]

    if not a.no_check:
        r = subprocess.run([sys.executable, os.path.join(HERE, "check_pcb.py"), a.board],
                           capture_output=True, text=True)
        last = (r.stdout.strip().splitlines() or ["?"])[-1]
        rep.append("check_pcb.py: %s" % last)
        print(rep[-1], flush=True)
        if "PASSED" not in last:
            print(r.stdout[-3000:])
            raise SystemExit("check_pcb.py failed; fix the board or use --no-check")

    ws = easyeda_cdp.connect()
    easyeda_cdp.load(ws, a.board, settle=40)
    easyeda_cdp.pour(ws, settle=a.pour_settle)
    drc = easyeda_cdp.drc_full(ws)
    rep.append("EasyEDA DRC: %s" % (", ".join("%s %d" % (k, v) for k, v in drc.items()
                                               if k != "__total") or "no errors"))
    print(rep[-1], flush=True)
    if drc.get("__total") and not a.allow_drc:
        raise SystemExit("EasyEDA DRC reports errors (%s); fix them or use --allow-drc" % drc)

    name, data = gerber_zip(ws)
    files = {}
    with zipfile.ZipFile(io.BytesIO(data)) as z:
        for n in z.namelist():
            files[n] = z.read(n)
    rep.append("EasyEDA wrote %s: %d files" % (name, len(files)))
    err = verify(files, doc, rep)
    zpath = os.path.join(a.out, NAME + "_gerber.zip")
    with zipfile.ZipFile(zpath, "w", zipfile.ZIP_DEFLATED) as z:
        for n in sorted(files):
            if n not in DROP:
                z.writestr(n, files[n])
    rep.append("%s: %s" % (os.path.basename(zpath), " ".join(sorted(n for n in files if n not in DROP))))

    dnp = dnp_refs()
    bom, nb = bom_csv(doc, dnp)
    open(os.path.join(a.out, NAME + "_bom.csv"), "w").write(bom)
    pp = pick_place(ws)
    open(os.path.join(a.out, NAME + "_cpl.csv"), "w").write(cpl_csv(pp, dnp))
    nparts = len(libs(doc))
    rep.append("BOM: %d lines, %d parts; pick and place: %d parts; DNP left out of both: %s"
               % (nb, nparts - len(dnp), len(pp) - len(dnp), ", ".join(sorted(dnp, key=natural))))
    if len(pp) != nparts:
        err.append("pick and place has %d parts, the board %d" % (len(pp), nparts))
    missing = sorted((r for r, v, p, l, s in libs(doc) if not l), key=natural)
    if missing:
        rep.append("no LCSC part number: %s" % " ".join(missing))

    rep += ["ERROR " + e for e in err]
    rep.append("FAB FILES OK" if not err else "FAB FILES FAILED: %d" % len(err))
    open(os.path.join(a.out, "fab_report.txt"), "w").write("\n".join(rep) + "\n")
    print("\n".join(rep[1:]))
    return 1 if err else 0


if __name__ == "__main__":
    sys.exit(main())

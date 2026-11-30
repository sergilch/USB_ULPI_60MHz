#!/usr/bin/env python3
"""export_assembly.py - BOM and coordinate (pick and place) files for the
assembly house, in the layout of its examples BOM-example.xlsx /
coordinate-example.xlsx (this directory):

  BOM (sheet "BOM"):        Name | Designator | Footprint | Supplier Part (LCSC)
      one line per orderable part (same MPN / LCSC / footprint), designators
      comma separated without spaces; Name = value and manufacturer part
      number for passives, manufacturer part number for the rest
  Coordinates (sheet "Sheet1"):
      Designator | Footprint | Mid X | Mid Y | Ref X | Ref Y | Pad X | Pad Y |
      Layer (T / B) | Rotation | Comment
      EasyEDA Std's own pick-and-place data (Fabrication -> Pick and Place):
      Mid = part centroid, Ref = footprint origin, Pad = pin 1 (C01 on J1),
      text with "mm" as in the example; same origin as the Gerbers of
      export_fab.py (the canvas origin = ZedBoard corner)

Parts marked DNP in the schematic BOM (../../bom/aio_board_bom.csv, column
Fitted) are left out of both files.  Rows of the coordinate file follow the
BOM lines.

The coordinates are checked independently of EasyEDA against the board JSON:
Ref = the footprint origin, Pad = the centre of that pad, layer = the
footprint's side, every BOM designator has exactly one coordinate row, and the
board's values / LCSC numbers agree with the schematic BOM.

  python3 export_assembly.py [--board FILE] [--out DIR] [--pnp FILE]
      -> DIR/usb_aio_board_BOM.xlsx, DIR/usb_aio_board_coordinates.xlsx,
         DIR/pnp_easyeda.json (EasyEDA's raw data), assembly_report.txt
         (DIR default build/fab)

--pnp FILE reuses a saved pnp_easyeda.json instead of starting EasyEDA (only
valid for the same board).  Otherwise the isolated EasyEDA instance
(easyeda_cdp.py) is used: not while another script uses it.

The .xlsx files are written directly (Office Open XML, no openpyxl needed).
"""
import argparse
import csv
import datetime
import json
import math
import os
import re
import sys
import zipfile
from xml.sax.saxutils import escape

sys.dont_write_bytecode = True
HERE = os.path.dirname(os.path.abspath(__file__))
PCB = os.path.join(HERE, "usb_aio_board_pcb.json")
SCH_BOM = os.path.normpath(os.path.join(HERE, "..", "..", "bom", "aio_board_bom.csv"))
K = 0.254                                  # mm per canvas unit
TOL = 0.011                                # mm (EasyEDA rounds to 0.01 mm)


def natural(ref):
    m = re.match(r"([A-Za-z_]+)(\d*)", ref)
    return (m.group(1), int(m.group(2) or 0)) if m else (ref, 0)


def zb(x, y):
    return (float(x) - 4000) * K, (3600 - float(y)) * K


# ----------------------------------------------------------------- inputs
def board_parts(doc):
    """ref -> dict(value, package, lcsc, mpn, side, origin, pads{num: (x, y)})"""
    out = {}
    for s in doc["shape"]:
        if not s.startswith("LIB~"):
            continue
        sub = s.split("#@$")
        head = sub[0].split("~")
        attr = head[3].split("`")
        a = dict(zip(attr[0::2], attr[1::2]))
        ref = [t.split("~")[10] for t in sub[1:] if t.startswith("TEXT~P~")][0]
        pads = {}
        for t in sub[1:]:
            g = t.split("~")
            if g[0] == "PAD":
                pads[g[8]] = zb(g[2], g[3])
        out[ref] = dict(value=a.get("Value", ""), package=a.get("package", ""),
                        lcsc=a.get("Supplier Part", ""), mpn=a.get("Manufacturer Part", ""),
                        side="B" if head[7:8] == ["2"] else "T", origin=zb(head[1], head[2]),
                        pads=pads)
    return out


def sch_bom(path):
    """ref -> dict(fitted, manufacturer, mpn, lcsc, value)"""
    out = {}
    for r in csv.DictReader(open(path, newline="")):
        for ref in r["Designator"].split(","):
            out[ref.strip()] = dict(fitted=r["Fitted"] == "yes", manufacturer=r["Manufacturer"],
                                    mpn=r["MPN"], lcsc=r["LCSC"], value=r["Value"])
    return out


def pnp_from_easyeda(board):
    import easyeda_cdp
    ws = easyeda_cdp.connect()
    easyeda_cdp.load(ws, board, settle=40)
    r = easyeda_cdp.command(ws, "pcb_generates_pick_and_place_file", [])
    if not r or r.startswith("E ") or r in ("NOBOARDOUTLINE", "CANVASORIGINANOMALY"):
        raise SystemExit("EasyEDA pick and place: %s" % r)
    return json.loads(r)


# ----------------------------------------------------------------- content
UNIT = {"R": "Ω", "C": "F", "L": "H"}


def pretty_value(ref, v):
    """'100nF' -> '100 nF', '4.7k' -> '4.7 kΩ', '33R' -> '33 Ω' (R only)."""
    kind = natural(ref)[0]
    m = re.fullmatch(r"(\d+(?:\.\d+)?)\s*([pnumkMG]?)([RFH]?)(.*)", v)
    if not m or kind not in UNIT:
        return v
    num, pre, unit, rest = m.groups()
    if kind == "R":
        if unit not in ("", "R"):
            return v
        unit = "Ω"
    elif unit == "":
        unit = UNIT[kind]
    rest = rest.strip()
    return "%s %s%s%s" % (num, "µ" if pre == "u" else pre, unit, (" " + rest) if rest else "")


def bom_lines(parts, sch):
    """[(name, [refs], footprint, lcsc)] in natural order of the first ref."""
    groups = {}
    for ref, p in parts.items():
        if not sch[ref]["fitted"]:
            continue
        groups.setdefault((p["mpn"], p["lcsc"], p["package"]), []).append(ref)
    lines = []
    for (mpn, lcsc, pkg), refs in groups.items():
        refs.sort(key=natural)
        kind = natural(refs[0])[0]
        vals = sorted({parts[r]["value"] for r in refs})
        if kind in ("R", "C", "L") and len(vals) == 1 and vals[0] != mpn:
            name = "%s %s" % (pretty_value(refs[0], vals[0]), mpn)
        elif kind == "FB" and len(vals) == 1:
            name = "Ferrite bead %s %s" % (vals[0], mpn)
        else:
            name = mpn or vals[0]
            if len(vals) == 1 and vals[0] not in (mpn, "") and not vals[0].startswith("SMA "):
                if vals[0].lower() not in mpn.lower():
                    name = "%s %s" % (vals[0], mpn)
            if vals[0].startswith("SMA "):
                name = "SMA jack %s" % mpn
        lines.append((name, refs, pkg, lcsc))
    lines.sort(key=lambda l: natural(l[1][0]))
    return lines


# ----------------------------------------------------------------- checks
def mm(s):
    m = re.fullmatch(r"(-?\d+(?:\.\d+)?)mm", s)
    if not m:
        raise ValueError("not a mm value: %r" % s)
    return float(m.group(1))


def check(parts, sch, pnp, lines):
    err = []
    by = {}
    for p in pnp:
        if p["pre"] in by:
            err.append("%s: twice in EasyEDA's pick and place" % p["pre"])
        by[p["pre"]] = p
    if set(by) != set(parts):
        err.append("pick and place / board differ: %s" % sorted(set(by) ^ set(parts)))
    if set(sch) != set(parts):
        err.append("schematic BOM / board differ: %s" % sorted(set(sch) ^ set(parts)))
    for ref, b in parts.items():
        s = sch.get(ref)
        if s and (s["lcsc"] != b["lcsc"] or s["mpn"] != b["mpn"]):
            err.append("%s: board LCSC / MPN %s / %s, schematic %s / %s"
                       % (ref, b["lcsc"], b["mpn"], s["lcsc"], s["mpn"]))
        p = by.get(ref)
        if not p:
            continue
        if p["TB"] != b["side"]:
            err.append("%s: layer %s, board %s" % (ref, p["TB"], b["side"]))
        if p["footprint"] != b["package"]:
            err.append("%s: footprint %s, board %s" % (ref, p["footprint"], b["package"]))
        if math.dist((mm(p["refX"]), mm(p["refY"])), b["origin"]) > TOL:
            err.append("%s: Ref (%s, %s), footprint origin (%.3f, %.3f)"
                       % (ref, p["refX"], p["refY"], *b["origin"]))
        pad = b["pads"].get(p["padNumber"])
        if pad is None:
            err.append("%s: pad %s not in the footprint" % (ref, p["padNumber"]))
        elif math.dist((mm(p["padX"]), mm(p["padY"])), pad) > TOL:
            err.append("%s: Pad %s (%s, %s), board (%.3f, %.3f)"
                       % (ref, p["padNumber"], p["padX"], p["padY"], *pad))
        want = "1" if "1" in b["pads"] else None
        if want and p["padNumber"] != want:
            err.append("%s: Pad is %s, not pin 1" % (ref, p["padNumber"]))
        if p["rotation"] not in (0, 90, 180, 270):
            err.append("%s: rotation %r" % (ref, p["rotation"]))
        mx, my = mm(p["centroidX"]), mm(p["centroidY"])
        xs = [x for x, y in b["pads"].values()]
        ys = [y for x, y in b["pads"].values()]
        if not (min(xs) - 3 <= mx <= max(xs) + 3 and min(ys) - 3 <= my <= max(ys) + 3):
            err.append("%s: Mid (%s, %s) outside its pads" % (ref, p["centroidX"], p["centroidY"]))
    fitted = [r for r in parts if sch.get(r, {}).get("fitted")]
    inbom = [r for _, refs, _, _ in lines for r in refs]
    if sorted(inbom) != sorted(fitted):
        err.append("BOM designators != fitted parts")
    return err


# ----------------------------------------------------------------- xlsx
def col(i):
    s = ""
    i += 1
    while i:
        i, r = divmod(i - 1, 26)
        s = chr(65 + r) + s
    return s


STYLES = """<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<styleSheet xmlns="http://schemas.openxmlformats.org/spreadsheetml/2006/main">
<fonts count="2"><font><sz val="11"/><name val="Calibri"/><family val="2"/></font>
<font><b/><sz val="11"/><name val="Calibri"/><family val="2"/></font></fonts>
<fills count="2"><fill><patternFill patternType="none"/></fill><fill><patternFill patternType="gray125"/></fill></fills>
<borders count="2"><border><left/><right/><top/><bottom/><diagonal/></border>
<border><left style="thin"><color auto="1"/></left><right style="thin"><color auto="1"/></right>
<top style="thin"><color auto="1"/></top><bottom style="thin"><color auto="1"/></bottom><diagonal/></border></borders>
<cellStyleXfs count="1"><xf numFmtId="0" fontId="0" fillId="0" borderId="0"/></cellStyleXfs>
<cellXfs count="5">
<xf numFmtId="0" fontId="0" fillId="0" borderId="0" xfId="0"/>
<xf numFmtId="0" fontId="0" fillId="0" borderId="1" xfId="0" applyBorder="1" applyAlignment="1"><alignment horizontal="left"/></xf>
<xf numFmtId="0" fontId="1" fillId="0" borderId="1" xfId="0" applyFont="1" applyBorder="1" applyAlignment="1"><alignment horizontal="left"/></xf>
<xf numFmtId="49" fontId="0" fillId="0" borderId="1" xfId="0" applyNumberFormat="1" applyBorder="1" applyAlignment="1"><alignment horizontal="left" wrapText="1" vertical="top"/></xf>
<xf numFmtId="0" fontId="0" fillId="0" borderId="1" xfId="0" applyBorder="1" applyAlignment="1"><alignment horizontal="left" vertical="top"/></xf>
</cellXfs>
<cellStyles count="1"><cellStyle name="Normal" xfId="0" builtinId="0"/></cellStyles>
</styleSheet>"""


def write_xlsx(path, sheet, rows, widths, wrap_cols=()):
    """rows[0] = header (bold); str -> text cell, int / float -> number."""
    out = []
    for i, row in enumerate(rows):
        cells = []
        for j, v in enumerate(row):
            ref = "%s%d" % (col(j), i + 1)
            st = 2 if i == 0 else (3 if j in wrap_cols else 4)
            if v is None or v == "":
                cells.append('<c r="%s" s="%d"/>' % (ref, st))
            elif isinstance(v, (int, float)):
                cells.append('<c r="%s" s="%d"><v>%s</v></c>' % (ref, st, v))
            else:
                cells.append('<c r="%s" s="%d" t="inlineStr"><is><t xml:space="preserve">%s</t></is></c>'
                             % (ref, st, escape(str(v))))
        out.append('<row r="%d">%s</row>' % (i + 1, "".join(cells)))
    ncol = max(len(r) for r in rows)
    cols = "".join('<col min="%d" max="%d" width="%s" customWidth="1"/>' % (j + 1, j + 1, w)
                   for j, w in enumerate(widths))
    ws = ('<?xml version="1.0" encoding="UTF-8" standalone="yes"?>\n'
          '<worksheet xmlns="http://schemas.openxmlformats.org/spreadsheetml/2006/main" '
          'xmlns:r="http://schemas.openxmlformats.org/officeDocument/2006/relationships">'
          '<dimension ref="A1:%s%d"/>'
          '<sheetViews><sheetView tabSelected="1" workbookViewId="0">'
          '<pane ySplit="1" topLeftCell="A2" activePane="bottomLeft" state="frozen"/>'
          '</sheetView></sheetViews><sheetFormatPr defaultRowHeight="15"/><cols>%s</cols>'
          '<sheetData>%s</sheetData>'
          '<autoFilter ref="A1:%s%d"/>'
          '<pageMargins left="0.5" right="0.5" top="0.75" bottom="0.75" header="0.3" footer="0.3"/>'
          '</worksheet>') % (col(ncol - 1), len(rows), cols, "".join(out), col(ncol - 1), len(rows))
    now = datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
    files = {
        "[Content_Types].xml":
            '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>\n'
            '<Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types">'
            '<Default Extension="rels" ContentType="application/vnd.openxmlformats-package.relationships+xml"/>'
            '<Default Extension="xml" ContentType="application/xml"/>'
            '<Override PartName="/xl/workbook.xml" ContentType="application/vnd.openxmlformats-officedocument.spreadsheetml.sheet.main+xml"/>'
            '<Override PartName="/xl/worksheets/sheet1.xml" ContentType="application/vnd.openxmlformats-officedocument.spreadsheetml.worksheet+xml"/>'
            '<Override PartName="/xl/styles.xml" ContentType="application/vnd.openxmlformats-officedocument.spreadsheetml.styles+xml"/>'
            '<Override PartName="/docProps/core.xml" ContentType="application/vnd.openxmlformats-package.core-properties+xml"/>'
            '<Override PartName="/docProps/app.xml" ContentType="application/vnd.openxmlformats-officedocument.extended-properties+xml"/>'
            '</Types>',
        "_rels/.rels":
            '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>\n'
            '<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships">'
            '<Relationship Id="rId1" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument" Target="xl/workbook.xml"/>'
            '<Relationship Id="rId2" Type="http://schemas.openxmlformats.org/package/2006/relationships/metadata/core-properties" Target="docProps/core.xml"/>'
            '<Relationship Id="rId3" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/extended-properties" Target="docProps/app.xml"/>'
            '</Relationships>',
        "xl/workbook.xml":
            '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>\n'
            '<workbook xmlns="http://schemas.openxmlformats.org/spreadsheetml/2006/main" '
            'xmlns:r="http://schemas.openxmlformats.org/officeDocument/2006/relationships">'
            '<sheets><sheet name="%s" sheetId="1" r:id="rId1"/></sheets>'
            '<definedNames><definedName name="_xlnm._FilterDatabase" localSheetId="0" hidden="1">'
            "'%s'!$A$1:$%s$%d</definedName></definedNames></workbook>"
            % (escape(sheet), sheet, col(ncol - 1), len(rows)),
        "xl/_rels/workbook.xml.rels":
            '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>\n'
            '<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships">'
            '<Relationship Id="rId1" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/worksheet" Target="worksheets/sheet1.xml"/>'
            '<Relationship Id="rId2" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/styles" Target="styles.xml"/>'
            '</Relationships>',
        "xl/styles.xml": STYLES,
        "xl/worksheets/sheet1.xml": ws,
        "docProps/core.xml":
            '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>\n'
            '<cp:coreProperties xmlns:cp="http://schemas.openxmlformats.org/package/2006/metadata/core-properties" '
            'xmlns:dc="http://purl.org/dc/elements/1.1/" xmlns:dcterms="http://purl.org/dc/terms/" '
            'xmlns:xsi="http://www.w3.org/2001/XMLSchema-instance">'
            '<dc:title>USB 2.0 AFE all-in-one board - %s</dc:title>'
            '<dcterms:created xsi:type="dcterms:W3CDTF">%s</dcterms:created>'
            '<dcterms:modified xsi:type="dcterms:W3CDTF">%s</dcterms:modified>'
            '</cp:coreProperties>' % (escape(sheet), now, now),
        "docProps/app.xml":
            '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>\n'
            '<Properties xmlns="http://schemas.openxmlformats.org/officeDocument/2006/extended-properties">'
            '<Application>export_assembly.py</Application></Properties>',
    }
    with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED) as z:
        for name, data in files.items():
            z.writestr(name, data)


# ----------------------------------------------------------------- main
def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--board", default=PCB)
    ap.add_argument("--out", default=os.path.join(HERE, "build", "fab"))
    ap.add_argument("--pnp", help="saved EasyEDA pick-and-place JSON instead of EasyEDA")
    ap.add_argument("--sch-bom", default=SCH_BOM)
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    doc = json.load(open(a.board))
    parts = board_parts(doc)
    sch = sch_bom(a.sch_bom)
    pnp = json.load(open(a.pnp)) if a.pnp else pnp_from_easyeda(a.board)
    if not a.pnp:
        json.dump(pnp, open(os.path.join(a.out, "pnp_easyeda.json"), "w"), indent=0)
    lines = bom_lines(parts, sch)
    err = check(parts, sch, pnp, lines)

    bom = [["Name", "Designator", "Footprint", "Supplier Part (LCSC)"]]
    bom += [[name, ",".join(refs), pkg, lcsc] for name, refs, pkg, lcsc in lines]
    by = {p["pre"]: p for p in pnp}
    co = [["Designator", "Footprint", "Mid X", "Mid Y", "Ref X", "Ref Y", "Pad X", "Pad Y",
           "Layer", "Rotation", "Comment"]]
    for _, refs, _, _ in lines:
        for r in refs:
            p = by[r]
            co.append([r, p["footprint"], p["centroidX"], p["centroidY"], p["refX"], p["refY"],
                       p["padX"], p["padY"], p["TB"], int(p["rotation"]), ""])
    fb = os.path.join(a.out, "usb_aio_board_BOM.xlsx")
    fc = os.path.join(a.out, "usb_aio_board_coordinates.xlsx")
    write_xlsx(fb, "BOM", bom, (42, 60, 40, 22), wrap_cols=(1,))
    write_xlsx(fc, "Sheet1", co, (12, 40, 11, 11, 11, 11, 11, 11, 7, 9, 10))

    dnp = sorted((r for r in parts if not sch[r]["fitted"]), key=natural)
    nolcsc = [(", ".join(refs), name) for name, refs, _, lcsc in lines if not lcsc]
    side = {s: sum(1 for row in co[1:] if row[8] == s) for s in "TB"}
    rep = ["board: %s" % os.path.abspath(a.board),
           "BOM: %d lines, %d parts placed (%d top, %d bottom)" % (
               len(lines), len(co) - 1, side["T"], side["B"]),
           "left out (DNP in the schematic): %s" % (", ".join(dnp) or "none"),
           "no LCSC part number (supply / source separately): %s" % (
               "; ".join("%s = %s" % x for x in nolcsc) or "none"),
           "coordinates: EasyEDA pick and place, origin = Gerber origin; Pad = pin 1 "
           "(J1: pin C01)"]
    rep += ["ERROR " + e for e in err]
    rep.append("ASSEMBLY FILES %s" % ("FAILED: %d" % len(err) if err else "OK"))
    open(os.path.join(a.out, "assembly_report.txt"), "w").write("\n".join(rep) + "\n")
    print("\n".join(rep))
    print(fb)
    print(fc)
    return 1 if err else 0


if __name__ == "__main__":
    sys.exit(main())

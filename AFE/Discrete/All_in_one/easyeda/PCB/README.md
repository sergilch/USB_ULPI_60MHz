# All-in-one AFE board: PCB (EasyEDA Std)

`gen_pcb.py` writes the EasyEDA Standard PCB `usb_aio_board_pcb.json` from the same merged design as the schematic (`../gen_schematic.py`: parts, nets, functional groups; footprints from the block boards' cached **JLCEDA/EasyEDA Official Library** data, https://lceda.cn/, https://easyeda.com).

The file contains:
- the board outline;
- the mounting holes;
- all 614 footprints, placed, with every pad on its net (the ratsnest shows);
- the ZedBoard outline and the FMC area on the Document layer, for reference.

**The board is fully routed by script** (0 open nets; GND through the Inner1 / Inner4 planes):
- `route_critical.py` does the critical nets: USB D+/D−, the LVDS pairs, skew tuning (see *Critical routing*);
- `route_fr.py` does everything else with **FreeRouting**, then a grid-router cleanup and rip-up, rounds every corner and pours the GND planes (see *Routing the rest*);
- `place_labels.py` puts every designator next to its part, clear of the pads;
- `export_fab.py`, `gen_assembly.py` and `gen_3d.py` produce the fab package, the assembly drawings and a 3D model (see *Manufacturing files*).

```sh
python3 gen_pcb.py                 # -> usb_aio_board_pcb.json (placed, unrouted), placement.csv
python3 route_critical.py          # -> critical nets routed + tuned, route_report.txt
FR_JAR=.../freerouting.jar python3 route_fr.py --prefan   # -> rest routed, rounded, planes
python3 place_labels.py            # -> designators placed, labels_report.txt
python3 check_pcb.py               # -> CHECK PASSED, preview.svg / preview.png
python3 export_fab.py              # -> build/fab: Gerber zip, BOM, CPL (EasyEDA DRC first)
python3 gen_assembly.py            # -> build/fab/usb_aio_board_assembly.pdf
python3 gen_3d.py                  # -> build/3d: .glb, HTML viewer, renders
```

Each step rewrites the JSON and keeps the earlier steps' copper, so run them in this order. `gen_pcb.py` drops all routing. `route_fr.py` takes about 1–2 h. **The committed board also has a small hand escape** at U311 (see *Routing the rest*), which a re-run does not reproduce.

`check_pcb.py` re-reads the JSON and checks it independently of the generator:
- every netlist pin is a pad on the right net;
- J1's pins sit at the carrier positions;
- every part is on the board, clear of the holes and of other parts (through-hole parts count on both sides);
- no bottom-side part is over the carrier;
- every routed track / arc / via is on a net and at least 0.152 mm from copper of other nets on its layer and from unplated holes. This uses exact geometry, with oval pads as capsules;
- every track, via, pad and hole is inside the outline and at least 0.2 mm from it (smallest now 0.253 mm);
- every designator is at least 0.15 mm from the pads and holes of its side, inside the outline and clear of the other designators (`place_labels.check`).

The file was also loaded into EasyEDA Std 6.5.61 (desktop) through its source API, the path *File Source → Create New Document* uses:
- **Parsed:** 614 footprints, 108 of them on the bottom, and 1985 pads, 1925 of them on nets, matching the netlist.
- **J1:** pins C1, C40, D1, G1 and H1 land at the measured coordinates.
- **DRC (finished board, after the pour):** **no errors**: no clearance or connection errors, and no incomplete connections (`export_fab.py`, `build/fab/fab_report.txt`). The Gerber check passes: 1424 vias, 77 plated holes, 4 unplated, outline 159.0 × 131.0 mm, both GND planes filled.

## Open it

1. In EasyEDA Std, create a new PCB.
2. Choose Design → *File Source* (the `<>` button).
3. Paste the contents of `usb_aio_board_pcb.json` and click **Create New Document**.

You can also put the PCB in a project with the schematic (`../usb_aio_board_sch.json`, opened the same way). The designators match, so *Design → Update PCB* works later.

The canvas origin is the **ZedBoard's bottom-left corner**, in mm, so the rulers read ZedBoard coordinates. The Y axis points up in this document. EasyEDA shows Y increasing downward on screen, so the rulers count down.

## Mechanics (DOC/ZedBoard_RevC.1_MechDrawing.pdf)

These positions were measured from the drawing's vector data and agree with its dimensions (35.81 / 67.31 / 98.81 mm).

| Item | ZedBoard coordinates (mm) |
|---|---|
| Carrier FMC J1, rows C / D / G / H | x = 149.25 / 150.52 / 154.33 / 155.60 |
| Pin 1 / pin 40 | y = 43.18 / 92.71 (centre 67.31) |
| Carrier standoff holes (M2.5) | (154.38, 35.81), (154.38, 98.81) |
| ZedBoard | 160.02 × 134.62, right edge x = 160.02 |
| XADC header J2 (tall, keep clear) | about x 137–153, y 106–114 |

- **J1 (ASP-134604-01)** is on the **bottom** side, with pin C1 over the carrier's C1. The stack height is 10 mm (VITA 57.1).
- **Outline, 159 × 131 mm:**
  - a strip over the carrier around J1, x 143–160.5, y 30.31–104.31;
  - the main body hanging past the ZedBoard's right edge, x 160.5–302, y 2.31–133.31. The top edge was moved up by 1 mm (from 132.31) at the fab's request: four vias north of U305 sat on it. No part moved. Two vias near other edges were moved inward by hand: MUXOUT_F by 0.15 mm to (143.52, 81.11), +5V_A_PLL by 0.2 mm to (161.17, 104.76), both in x and y; a re-run of the router does not reproduce this.

  The first layout was 119 mm wide (body to x = 262). Neither router could finish it: the nets around the dense fine-pitch ICs of the CDR / PLL blocks stayed open. A spacing study (`BOARD_DX` = body width added, `GAP_PART` = gap between parts, `RING` = free ring around fine-pitch parts, all environment variables of `gen_pcb.py`) chose 159 mm with 1.0 / 1.0 mm gaps. That is now the default; `BOARD_DX=0 GAP_PART=0.5 RING=0.7` gives the old 119 mm placement.

  The standard 69 × 76.5 mm VITA outline holds about a third of the parts (6900 mm² of footprints).
- **Holes:**
  - 2 × Ø2.7 mm plated (GND) at the carrier standoffs, for M2.5 × 10 mm standoffs;
  - 4 × Ø3.2 mm plated (GND) in the body corners, for support posts.

  The board is held by the FMC connector at one end. **Support the far end**, for example with posts from the bench or a base plate that also carries the ZedBoard. Do not let J1 carry a 159 × 131 mm lever.
- **No bottom-side parts over the carrier** (x < 160.5).

## Placement

Each block gets a region. On the 159 mm board the block regions are stretched in x by `BOARD_DX`; the table gives the 159 mm values. The schematic's functional groups (the boxes on the sheets) are packed as units, so a circuit stays together with its passives.

| Block | Region (mm) | Placement notes |
|---|---|---|
| CDR | x 160.5–244.8, y 2.3–68 | SMA row on the bottom edge |
| PLL | x 160.5–244.8, y 73–132.3 | SMA row on the top edge |
| TX | x 244.8–302, y 2.3–88.4 | |
| RX | x 244.8–302, y 91.6–132.3 | |
| USB corridor | y 87.8–92.2, x 273.6–302 | J102 at the right edge (y = 90, opening outward), ESD U112, then every D+/D− tap on its line, then U111 at the west end; the taps' groups are packed next to it |
| common | next to J1 | FRU EEPROM, power LED |

- **Routing channel:** a band at y 68–73 (x 186–245) is kept free for the FMC signals to TX/RX.
- **Bottom side:** the 100 nF caps that connect only a supply rail and GND go there, under their group's IC (108 parts).
- **Gaps:** 1.0 mm between parts (`GAP_PART`), 1.4 mm between groups.
- **Fanout ring:** fine-pitch parts (pitch ≤ 0.7 mm: QFN, TSSOP, MSOP, SC-70) are packed with a free 1.0 mm ring around them, and their bottom decaps stay out of it, so the pins can escape (`RING`).
- **VCOs:** the two VCOs are about 70 mm apart, PLL4 top-left and CDR4 bottom-centre (see the README's *Before layout* section).
- **Pair blocks:** a P/N pair of equal two-pin parts, such as the AC-coupling caps of an LVDS pair, is packed as one block with P directly above N. Partners are found by the mirrored net (`…_P…` ↔ `…_N…`). The pair's lines then end side by side, which removes most of the skew before tuning.
- **Near J1:** groups on an FMC LVDS pair are packed as close to that pair's J1 pins as they fit, like the USB tap groups at their corridor.
- **Nudges after routing:** `NUDGE` in `gen_pcb.py` moves single parts after the automatic packing (only on the default 159 mm board): U317 (VP regulator) 1.6 mm north, so U311's east pins can escape.
- **Coordinates:** `placement.csv` lists every part with its side, centre, rotation and group.

The placement is grouped and legal, but not hand-tuned for loop area: check the decoupling and the VCO / loop-filter loops before ordering.

## Layer stack (6 layers)

| Layer | EasyEDA layer | Use |
|---|---|---|
| L1 | TopLayer | signals, components |
| L2 | Inner1 | solid **GND** |
| L3 | Inner2 | signals (LVDS from the FMC, slow controls) |
| L4 | Inner3 | power islands: +3V3_*, +5V_A_*, VADJ, 12 V |
| L5 | Inner4 | solid **GND** |
| L6 | BottomLayer | signals, decoupling caps |

The inner layers are switched on in the layer list. Check the layer count in *Layer Manager* (6) before routing.

## Critical routing (`route_critical.py`)

| Nets | Layer | Geometry |
|---|---|---|
| USB D+ / D− (90 Ω diff) | Top over L2 GND | Two 0.41 mm (~45 Ω) lines at y = 90.95 / 89.05 from J102 through U112 to U111. Every tap (R134/135, D106/107, C118/119, R209/210, R155/156, R129/130, R131) sits on its line with a stub under 1 mm. J102 A6/B6 and A7/B7 and the D+/D− swap at U111 are finished with short stubs and vias. |
| FMC LVDS pairs CLK_RX, HS_RXD, DPAT, CLK60_A, CLK_BIT_A, TX_IN_P, TX_IN_N, RX_OUT; on-board RX_CDR (100 Ω diff) | Inner2 (L3), stripline | Coupled, w 0.16 / s 0.22 mm. On Top/Bottom only if Inner2 is full: w 0.20 / s 0.17 mm. Each pair runs from a launch point next to J1 (or U216) to its receiver group. J1 breakouts use 0.16 mm stubs with dog-bone vias; the other pads hang on the far end of the pair. |

**Vias:** 0.508 / 0.254 mm, the DRC rule default. `route_report.txt` lists the layer each pair took.

**Skew tuning:** after routing, the script measures each pair's copper length from the source pin to its matched end. The ends are the series AC caps, or U105 / U106 for TX_IN, so the shunt bias and termination branches don't count.
- Before measuring, it trims track ends that touch nothing back to the last joint.
- It adds rectangular bumps (pitch 0.6 mm, height 0.15–2.5 mm) to the shorter line on a free stretch of its path, until |P − N| ≤ 0.25 mm.

Current result on the 159 mm board (`route_report.txt`; re-measured on the finished board, the rest of the routing does not touch this copper):

| Pair | Ends | Length | Skew untuned → tuned |
|---|---|---|---|
| CLK_RX | J1 → C440 / C441 | 20.2 mm | −4.35 → 0.00 mm |
| HS_RXD | J1 → C442 / C443 | 29.3 mm | −9.08 → 0.00 mm |
| DPAT | J1 → C421 / C422 | 13.7 mm | −2.06 → 0.00 mm |
| CLK60_A | J1 → C365 / C366 | 53.1 mm | +1.24 → 0.00 mm |
| CLK_BIT_A | J1 → C363 / C364 | 25.1 mm | +0.90 → 0.00 mm |
| TX_IN_P | J1 → U105 | 101.1 mm | −2.21 → 0.00 mm |
| TX_IN_N | J1 → U106 | 95.9 mm | −1.95 → 0.00 mm |
| RX_OUT | J1 → C237 / C238 | 122.6 mm | +0.77 → 0.00 mm |
| RX_CDR | U216 → C474 / C475 | 102.3 mm | −1.95 → 0.00 mm |

Tuning bumps are never placed inside the pad area of an IC or connector (`clip_box` cuts those stretches out of the free path).

These are intra-pair lengths only. Skew between pairs (for example CLK_RX vs HS_RXD) is the FPGA IDELAY's job.

**Widths are estimates.** They assume a JLC06161H-7628-class stack: 0.21 mm prepreg L1–L2, εr ≈ 4.4, about 0.3 mm to each plane around L3. **Before ordering, take the final widths from the fab's impedance calculator** and re-run with the new values (`LVDS_W*`, `LVDS_S*`, `USB_W` at the top of the script).

**Still open:**
- **Plane reference:** L3 references L2 GND and L4 power. Keep the L4 islands solid under the pairs, or move the islands.


## Routing the rest (`route_fr.py`)

`route_fr.py` keeps the critical copper (locked) and routes everything else with **FreeRouting 2.6** (https://github.com/freerouting/freerouting) in batch mode. The module docstring has the details.

| Step | What |
|---|---|
| 0. Pre-fanout (`--prefan`) | `route_rest.py`'s fine-pitch fanout (keep-out zone, one lane per pin, staggered dog-bone vias) and a GND stitching via for every SMD GND pad, locked, so FreeRouting starts from escaped pins |
| 1. DSN | EasyEDA (isolated instance, `easyeda_cdp.py`) exports the Specctra DSN; patched: Inner1 / Inner4 GND planes, 45° only, rails (0.41 mm, 0.61 / 0.305 mm vias) on Top / Inner3 / Bottom, signals (0.16 mm, 0.508 / 0.254 mm vias) on Top / Inner2 / Inner3 / Bottom, clearance 0.16 mm |
| 2. FreeRouting | `java -jar $FR_JAR -de board.dsn -do board.ses -mp 40` (passes `--passes`, time limit `--timeout`) |
| 3. Import | SES wires / vias → TRACK / VIA |
| 4. Cleanup | the grid router of `route_rest.py` re-routes what is open or too close (exact clearance check), twice, the second time with rails at signal width |
| 5. Rip-up | for each net still open: remove the unlocked, non-critical, non-GND copper near its open ends (stub / end / line modes, growing radius), route it first, re-route the victims; a try is kept only if fewer nets are open |
| 6. Finish | floating copper removed, every corner replaced by a tangent arc (`round_corners.py`), GND copper areas on Inner1 / Inner4 |

Options:
- `--critical FILE`: take the critical copper from another `route_critical.py` output of the same placement (e.g. after re-tuning).
- `--resume`: start again from `WORK/board_preround.json` (saved by every run before rounding): rip-up, then step 6. No FreeRouting needed.
- `--resume --placement FILE`: put the routed copper on the placement of FILE (`gen_pcb.py` output after a `NUDGE`); copper on / near the moved parts is removed and re-routed, moved GND pads get a via.
- `--import-ses`: import an existing `WORK/board.ses`.

Setup: Java ≥ 25 (`JAVA`, else the newest in `/usr/lib/jvm`), `FR_JAR` (default `build/freerouting/freerouting.jar`, not in git), EasyEDA Std desktop for the DSN export (`EASYEDA`, see `easyeda_cdp.py`).

**Arcs.** `round_corners.py` replaces each corner of a track by an ARC (target radius 0.5 mm on signal tracks, 1.0 mm on wide ones, stepped down to fit the segment lengths and the clearance); a corner stays square where other copper of the net joins at its vertex. EasyEDA's ARC path is `M x0 y0 A r r 0 0 sweep x1 y1` in canvas coordinates (Y down), sweep 1 = clockwise on screen.

**Hand escape at U311 (ADF4002).** ADF_CLK / ADF_DATA / ADF_LE (pins 12 / 13 / 11) leave the east row under the RX_OUT pair; no automatic order fitted all three. In the committed board ADF_CLK runs straight on Top from pin 12 to its via at (207.93, 99.72), ADF_LE goes on Top to a via at (205.9, 100.3), and the ADF_DATA via sits at (205.10, 100.22); the rest was re-routed by the cleanup and checked like everything else.

**Current result:**
- 0 open nets (`pcbgeo.incomplete`), GND joined through the planes.
- 5878 tracks, 3742 arcs, 1424 vias; tracks per layer: Top 5094, Inner2 1507, Inner3 1494, Bottom 1525 (segments + arcs).
- `check_pcb.py`: CHECK PASSED, 0 clearance problems on 42 726 track / arc segments and via layers.

`route_rest.py` is now the helper library of `route_fr.py` (fanout, GND vias, grid router). Run alone it is the older all-grid router; `route_rest_report.txt` is its result on the 119 mm board (58 nets left open), kept for comparison.

## Silkscreen (`place_labels.py`)

Every designator is moved next to its part so that the text, as EasyEDA draws it, stays ≥ 0.15 mm from every pad and hole of its side, 0.3 mm inside the outline and 0.15 mm from other designators. Candidates around the body (all four sides, horizontal / vertical, 1.0 mm then 0.8 mm text, inside large IC bodies) are scored; the most constrained parts go first. A designator with no legal place is hidden and listed.

Result (`labels_report.txt`): 613 of 614 placed (596 at 1.0 mm, 17 at 0.8 mm), **C118 hidden** (in the USB corridor, no room). `--check --easyeda` loads the board into EasyEDA and confirms every drawn glyph lies inside the box used (overhang ≤ 0.001 mm).

## Manufacturing files

| Script | Output (`build/`, not in git) |
|---|---|
| `export_fab.py` | `fab/usb_aio_board_gerber.zip` (EasyEDA's own Gerber / drill export, Document layer and order note removed), `usb_aio_board_bom.csv` (JLC: Comment, Designator, Footprint, LCSC Part #), `usb_aio_board_cpl.csv` (pick and place, EasyEDA centroids), `fab_report.txt`. Runs `check_pcb.py`, pours the planes and runs EasyEDA's DRC first (stops on errors unless `--allow-drc`), then checks the files independently: layers, format, outline 159.0 × 131.0 mm, drill counts, filled planes. |
| `export_assembly.py` | `fab/usb_aio_board_BOM.xlsx` (sheet *BOM*: Name, Designator, Footprint, Supplier Part (LCSC)) and `fab/usb_aio_board_coordinates.xlsx` (Designator, Footprint, Mid / Ref / Pad X Y, Layer T/B, Rotation, Comment): the assembly house's format (`BOM-example.xlsx`, `coordinate-example.xlsx`). Coordinates are EasyEDA's pick and place (Pad = pin 1, J1 pin C01), in the Gerber origin, checked against the board JSON. DNP parts of the schematic BOM are left out; `assembly_report.txt` lists them and the parts without an LCSC number. `--pnp build/fab/pnp_easyeda.json` reruns without EasyEDA. |
| `gen_assembly.py` | `fab/usb_aio_board_assembly.pdf`, A3, 16 sheets: top / bottom overview (bottom mirrored, as seen from below), 2 × 2 enlarged tiles per side, parts list with the sheet of each part. Pin 1 marked on polarized parts. Needs `rsvg-convert`. |
| `gen_3d.py` | `3d/usb_aio_board_3d.glb` (glTF 2.0), `usb_aio_board_3d.html` (self-contained WebGL viewer), `render_{iso,top,bottom,isob,front}.png`. Board textures from the real copper / mask / silkscreen; parts as simple bodies (heights from the 3D-model names). |

EasyEDA's `Drill_PTH_Through.DRL` holds every plated hole, the vias included; `Drill_PTH_Through_Via.DRL` repeats the vias alone. The USB-C shield tabs are routed slots (G85). Six parts have no LCSC number in the BOM (J1, Q101–Q103, Q201, Q202): source them separately or mark them DNP for assembly. The DNP parts of the schematic (R134, R135, R140, R141) are left out of the BOM and pick-and-place files of both scripts.

Tell the fab: **6 layers**, top to bottom GTL, G1 (Inner1 GND), G2 (Inner2), G3 (Inner3), G4 (Inner4 GND), GBL; 1.6 mm; controlled impedance (see below).

`export_fab.py`, `place_labels.py --check --easyeda` and the renders of `gen_3d.py` use the isolated headless EasyEDA instance (`easyeda_cdp.py`, never your own session). Run them one at a time.

## Next steps before ordering

1. **Impedance.** Take track widths from the fab's 6-layer impedance calculator (for example JLCPCB JLC06161H-7628): **100 Ω differential** for the FMC LVDS pairs and **90 Ω differential** for USB D+/D− over unbroken GND. Then re-run `route_critical.py` (`LVDS_W*`, `LVDS_S*`, `USB_W`) and the rest of the flow. `DRCRULE` has *Default* 0.152 mm track / clearance, 0.508 / 0.254 mm via, and *Power* for the rails (same minimums; the rails run 0.41 mm).
2. **Plane reference.** L3 (Inner2) signals reference L2 GND and L4 (Inner3) rails. Keep the Inner3 rail tracks away from under the LVDS pairs, or pour the power islands solid.
3. **Review** the loops of the decoupling caps, VCOs and loop filters, the C118 designator, and the fab's DFM report on the Gerber zip.

## Files

| File | Content |
|---|---|
| `gen_pcb.py` | generator: outline, holes, regions, group packing, footprint transforms (rotation / bottom mirror), EasyEDA PCB JSON |
| `route_critical.py` | first-pass router for the critical nets (A* on a 0.1 mm grid; Top / Inner2 / Bottom, vias, coupled pairs), dangling-end trim and intra-pair skew tuning |
| `route_report.txt` | per pair: routed or not, the layer of the coupled section, P / N lengths and skew |
| `route_fr.py` | FreeRouting flow for everything else: DSN export / patch, FreeRouting, import, cleanup, rip-up, `--resume` / `--placement`, arcs, planes |
| `route_rest.py` | grid-router library (fine-pitch fanout, GND vias, A* routing with exact checks); alone, the older all-grid router |
| `route_rest_report.txt` | `route_rest.py`'s result on the 119 mm board (reference) |
| `round_corners.py` | tangent arcs at track corners, clearance-checked |
| `pcbgeo.py` | exact geometry of the EasyEDA JSON: pads, tracks, arcs, vias, clearance, connectivity |
| `easyeda_cdp.py` | starts / drives an isolated headless EasyEDA Std (Xvfb + Chrome DevTools Protocol) |
| `place_labels.py`, `labels_report.txt` | designator placement and its report |
| `check_pcb.py` | independent checks (placement, routed-copper clearance, designators) plus the preview |
| `export_fab.py`, `export_assembly.py`, `gen_assembly.py`, `gen_3d.py` | fab package, assembly BOM / coordinates (.xlsx), assembly drawings, 3D model (see *Manufacturing files*) |
| `usb_aio_board_pcb.json` | EasyEDA Std PCB source (open as above) |
| `placement.csv` | ref, value, package, block, side, x, y (ZedBoard mm), rotation, group |
| `preview.svg`, `preview.png` | placement and routing overview (top solid, bottom dashed, ZedBoard edge grey; tracks Top red, Inner2 green, Inner3 orange, Bottom blue) |

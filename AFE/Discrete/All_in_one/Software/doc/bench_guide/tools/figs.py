import os, sys
OUT = sys.argv[1]
F = "font-family='Noto Sans, DejaVu Sans, Arial, sans-serif'"
def svg(name, w, h, body):
    with open(os.path.join(OUT, name + ".svg"), "w") as f:
        f.write(f"<svg xmlns='http://www.w3.org/2000/svg' xmlns:xlink='http://www.w3.org/1999/xlink' width='{w}' height='{h}' viewBox='0 0 {w} {h}' {F}>"
                f"<defs><marker id='a' markerWidth='10' markerHeight='8' refX='9' refY='4' orient='auto'><path d='M0,0 L10,4 L0,8 z' fill='#333'/></marker>"
                f"<marker id='r' markerWidth='10' markerHeight='8' refX='9' refY='4' orient='auto'><path d='M0,0 L10,4 L0,8 z' fill='#c62828'/></marker></defs>"
                f"<rect width='{w}' height='{h}' fill='white'/>{body}</svg>")
def box(x, y, w, h, title, lines=(), fill="#eef3fb", stroke="#3b5b8c", ts=16, ls=13, bold=True):
    s = f"<rect x='{x}' y='{y}' width='{w}' height='{h}' rx='8' fill='{fill}' stroke='{stroke}' stroke-width='2'/>"
    s += f"<text x='{x+w/2}' y='{y+24}' text-anchor='middle' font-size='{ts}' font-weight='{'bold' if bold else 'normal'}' fill='#1a1a1a'>{title}</text>"
    for i, l in enumerate(lines):
        s += f"<text x='{x+w/2}' y='{y+46+i*(ls+5)}' text-anchor='middle' font-size='{ls}' fill='#333'>{l}</text>"
    return s
def line(pts, col="#333", w=2.5, dash="", arrow=""):
    d = " ".join(f"{x},{y}" for x, y in pts)
    m = f" marker-end='url(#{arrow})'" if arrow else ""
    return f"<polyline points='{d}' fill='none' stroke='{col}' stroke-width='{w}' stroke-dasharray='{dash}'{m}/>"
def text(x, y, t, size=13, anchor="middle", col="#333", weight="normal", style="normal"):
    return f"<text x='{x}' y='{y}' text-anchor='{anchor}' font-size='{size}' fill='{col}' font-weight='{weight}' font-style='{style}'>{t}</text>"

# ---- 1 bench overview
b = box(330, 20, 340, 90, "PC  (Windows 10/11)", ["AFE Test Bench (afebench.exe)", "Python CLI for the scope (afebench_cli.py)"])
b += box(40, 200, 330, 200, "Board A", ["AFE board on FMC", "ZedBoard Rev D (VADJ = 2.5 V)", "CH340 on PMOD JA", "SW1:SW0 block select", "USB-C J102"], fill="#fdf1e6", stroke="#b26a1f")
b += box(630, 200, 330, 200, "Board B", ["AFE board on FMC", "ZedBoard Rev D (VADJ = 2.5 V)", "CH340 on PMOD JA", "SW1:SW0 block select", "USB-C J102"], fill="#fdf1e6", stroke="#b26a1f")
b += box(370, 470, 260, 110, "Tektronix TDS7404", ["4 GHz, 10 GS/s (2 ch)", "LAN (VXI-11)", "CH1 = D+, CH2 = D-"], fill="#eaf6ea", stroke="#2e7d32")
b += line([(380, 110), (205, 200)], arrow="a") + text(240, 150, "USB → CH340 (COM a)", anchor="end")
b += line([(620, 110), (795, 200)], arrow="a") + text(760, 150, "USB → CH340 (COM b)", anchor="start")
b += line([(600, 110), (600, 470)], col="#2e7d32", dash="8 5", arrow="a") + text(610, 300, "Ethernet", anchor="start", col="#2e7d32")
b += line([(370, 380), (630, 380)], col="#c62828", w=4) + text(465, 370, "USB-C ↔ USB-C cable", col="#c62828", weight="bold") + text(465, 400, "D+ / D- / GND only (no VBUS)", size=12, col="#c62828")
b += line([(205, 400), (205, 525), (370, 525)], col="#2e7d32", w=2.5, dash="3 4", arrow="a") + text(215, 470, "probes / SMA fixture", anchor="start", col="#2e7d32")
svg("fig1_bench", 1000, 600, b)

# ---- 2 CH340 wiring
b = text(500, 30, "PMOD JA (top row, as seen from the board edge)  ↔  CH340 adapter", size=17, weight="bold")
pins = [("JA1", "-", "#ddd"), ("JA2", "FPGA TXD", "#ffe0b2"), ("JA3", "FPGA RXD", "#ffe0b2"), ("JA4", "-", "#ddd"), ("JA5", "GND", "#cfd8dc"), ("JA6", "3.3 V", "#ffcdd2")]
for i, (p, n, c) in enumerate(pins):
    x = 80 + i * 70
    b += f"<rect x='{x}' y='70' width='60' height='60' rx='4' fill='{c}' stroke='#555' stroke-width='1.5'/>"
    b += text(x + 30, 98, p, size=14, weight="bold") + text(x + 30, 118, n, size=10)
b += f"<rect x='640' y='60' width='280' height='230' rx='10' fill='#e3f2fd' stroke='#1565c0' stroke-width='2'/>" + text(780, 88, "CH340 USB-UART", size=16, weight="bold")
ad = [("RXD", 130), ("TXD", 175), ("GND", 220), ("VCC  (leave open)", 265)]
for n, y in ad:
    b += f"<circle cx='655' cy='{y}' r='7' fill='#1565c0'/>" + text(672, y + 5, n, size=14, anchor="start")
b += line([(180, 130), (180, 230), (520, 230), (520, 130), (648, 130)], col="#e65100", w=3, arrow="a")
b += line([(645, 175), (560, 175), (560, 250), (250, 250), (250, 132)], col="#6a1b9a", w=3, arrow="a")
b += line([(390, 130), (390, 270), (600, 270), (600, 220), (648, 220)], col="#37474f", w=3)
b += text(340, 222, "JA2 → RXD", size=12, col="#e65100") + text(475, 246, "TXD → JA3", size=12, col="#6a1b9a")
b += f"<line x1='492' y1='100' x2='522' y2='100' stroke='#c62828' stroke-width='2'/>" + text(530, 92, "JA6 / JA12 3.3 V:", size=12, anchor="start", col="#c62828") + text(530, 108, "do NOT connect", size=12, anchor="start", col="#c62828", weight="bold")
b += f"<rect x='640' y='305' width='280' height='50' rx='6' fill='#ffebee' stroke='#c62828'/>" + text(780, 326, "I/O level jumper: 3.3 V", size=14, col="#c62828", weight="bold") + text(780, 345, "check TXD idle ≈ 3.3 V with a DMM", size=12, col="#c62828")
b += text(60, 330, "921600 Bd, 8N1, no flow control", size=14, anchor="start") + text(60, 352, "GND may also be JA11 (bottom row)", size=12, anchor="start")
svg("fig2_ch340", 1000, 380, b)

# ---- 4 workflow
steps = [("1", "Prepare each ZedBoard", "VADJ 2.5 V, JTAG boot, AFE on FMC, CH340"),
         ("2", "Power up, load bitstream", "aio_fpga_top.bit; LD0 (MMCM lock) on"),
         ("3", "Connect the software", "port, board serial, link check, Identify"),
         ("4", "Bring up each board", "TX → RX → PLL → CDR, or the Board wizard (X-5)"),
         ("5", "Apply calibration", "Calibration window → Apply calibrated defaults"),
         ("6", "Two-board cable tests", "USB-C cable; Y1–Y7 both directions → Y9 report"),
         ("7", "Scope measurements", "HS eye (E5/E7), FS / LS edges (E6)"),
         ("8", "Reports and archive", "HTML reports, JSON / CSV, calibration DB")]
b = ""
for i, (n, t, s) in enumerate(steps):
    col, row = i % 2, i // 2
    x, y = 30 + col * 490, 20 + row * 120
    b += f"<rect x='{x}' y='{y}' width='440' height='90' rx='10' fill='#eef3fb' stroke='#3b5b8c' stroke-width='2'/>"
    b += f"<circle cx='{x+40}' cy='{y+45}' r='24' fill='#3b5b8c'/>" + text(x + 40, y + 53, n, size=22, col="white", weight="bold")
    b += text(x + 80, y + 40, t, size=17, anchor="start", weight="bold", col="#1a1a1a") + text(x + 80, y + 66, s, size=13, anchor="start")
    if i < 7:
        if col == 0:
            b += line([(x + 440, y + 45), (x + 488, y + 45)], arrow="a")
        else:
            b += line([(x + 220, y + 90), (x + 220, y + 105), (250, y + 105), (250, y + 118)], arrow="a")
svg("fig4_sequence", 1000, 500, b)

# ---- 5 scope hookups
def board(x, y, label="AFE board A"):
    return box(x, y, 170, 70, label, ["TX, USB-C J102"], fill="#fdf1e6", stroke="#b26a1f", ts=14, ls=12)
def scope(x, y, l1, l2):
    return box(x, y, 210, 80, "TDS7404", [l1, l2], fill="#eaf6ea", stroke="#2e7d32", ts=14, ls=12)
b = text(30, 34, "A  HS eye at the connector (50 Ω inputs are the far-end load)", size=16, anchor="start", weight="bold")
b += board(30, 55) + box(290, 60, 180, 60, "USB-C → SMA", ["fixture"], fill="#f3e5f5", stroke="#6a1b9a", ts=14, ls=12) + scope(640, 50, "TCA-SMA on CH1 + CH2", "50 Ω, 4 GHz")
b += line([(200, 90), (290, 90)], w=3) + line([(470, 80), (640, 80)], col="#6a1b9a", w=3) + line([(470, 105), (640, 105)], col="#6a1b9a", w=3)
b += text(555, 74, "SMA D+ → CH1", size=12) + text(555, 148, "SMA D- → CH2 (matched length)", size=12)
b += text(870, 85, "--load 50", size=13, anchor="start", weight="bold") + text(870, 105, "board A: HS_TERM_EN on", size=12, anchor="start")
y0 = 190
b += text(30, y0 + 4, "B  HS on the live link (termination sweep, far end)", size=16, anchor="start", weight="bold")
b += board(30, y0 + 25) + board(560, y0 + 25, "AFE board B") + scope(790, y0 + 20, "2 × P7240 on CH1 + CH2", "20 kΩ, 4 GHz")
b += line([(200, y0 + 60), (560, y0 + 60)], col="#c62828", w=4) + text(380, y0 + 50, "USB-C cable", col="#c62828")
b += line([(540, y0 + 60), (540, y0 + 115), (895, y0 + 115), (895, y0 + 102)], col="#2e7d32", w=2.5, dash="4 4", arrow="a")
b += text(700, y0 + 135, "probe tips on D+ / D- at board B's connector, short ground", size=12)
y1 = 380
b += text(30, y1 + 4, "C  FS / LS edges and crossover (high impedance only)", size=16, anchor="start", weight="bold")
b += board(30, y1 + 25) + box(290, y1 + 25, 220, 70, "FS / LS fixture", ["50 pF per wire (LS: 600 pF)"], fill="#f3e5f5", stroke="#6a1b9a", ts=14, ls=12)
b += scope(690, y1 + 20, "2 × P7240, or 2 × TCA-1MEG", "+ passive 10× probes")
b += line([(200, y1 + 60), (290, y1 + 60)], w=3) + line([(510, y1 + 60), (690, y1 + 60)], col="#2e7d32", w=2.5, dash="4 4", arrow="a")
b += f"<rect x='290' y='{y1+110}' width='610' height='34' rx='6' fill='#ffebee' stroke='#c62828'/>" + text(595, y1 + 133, "Never connect FS / LS (3.3 V) to the 50 Ω inputs (TCA-SMA)", size=14, col="#c62828", weight="bold")
svg("fig5_scope", 1100, 540, b)

# ---- 3 board callouts over the PCB preview
import base64
img = "data:image/png;base64," + base64.b64encode(open(sys.argv[2], "rb").read()).decode()
calls = [(975, 288, 1090, 250, "J102  USB-C (D+ / D-)"), (100, 410, 110, 975, "J1  FMC to the ZedBoard (bottom side)"),
         (232, 68, 250, -25, "PLL SMA: J302 REF_EXT · J304 · J306 · J307"), (232, 780, 250, 885, "CDR SMA: J403 / J402 DIN · J404 CLK_RX · J405 · J407"),
         (770, 410, 1090, 410, "TX block (red)"), (760, 140, 1090, 120, "RX block (orange)")]
b = f"<image x='100' y='60' width='1010' height='838' xlink:href='{img}'/>"
for x, y, tx, ty, t in calls:
    X, Y = x + 100, y + 60
    TX, TY = tx + 100, ty + 60
    b += f"<circle cx='{X}' cy='{Y}' r='22' fill='none' stroke='#c62828' stroke-width='4'/>"
    b += line([(X, Y), (TX, TY)], col="#c62828", w=2.5)
    anchor = "start" if TX >= X else "end"
    b += f"<rect x='{TX - (0 if anchor=='start' else len(t)*8.6)-4}' y='{TY-18}' width='{len(t)*8.6+8}' height='26' fill='white' opacity='0.9'/>" + text(TX, TY, t, size=15, anchor=anchor, col="#c62828", weight="bold")
svg("fig3_board", 1500, 1060, b)

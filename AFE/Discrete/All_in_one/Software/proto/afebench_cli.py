#!/usr/bin/env python3
"""afebench_cli.py - command-line front end of the AFE Test Bench prototype

    python3 afebench_cli.py PORT [options] COMMAND [args]
    python3 afebench_cli.py ports | functions | procedures | decode FILE | tx-packet ...

PORT:   COM7 | /dev/ttyUSB0          serial (CH340 / FTDI), --baud (921600)
        tcp:HOST:PORT                 raw TCP (e.g. serve-emu below)
        emu | emu:N                   in-process emulator, SW1:SW0 = N (0 TX .. 3 CDR);
                                      guided switches and [M] readings are answered by
                                      the emulator (--operator console to answer yourself).
                                      Every command starts a fresh board: for state that
                                      lasts across commands use serve-emu and tcp:
OPTIONS: --block NAME (wait for that block)  --serial ID (board serial: results and
        calibration)  --out DIR (results, default results/)  --log FILE (decoded
        transcript, C9)  --json

REGISTERS (the block the switches select answers)
    id | link-check [-n 1000] | status | regs
    select TX|RX|PLL|CDR|switches      block select over the UART (FW-1); `switches`
                                       gives it back to SW1:SW0
    set REG=VALUE | REG.FIELD=VALUE ... [--verify]     values: 123, 0x7B, enum names
    pulse REG.FIELD                    e.g. CTRL.CLR (CDR), TRIG.ARM (RX)
    raw "W 0D 02" "R 0E" "D 0 16"      raw frames (hex, as in the board docs)
    watch REG ... [--interval 0.2] [-n 0]   poll, mark changes (C3 / R4)
    reset-check [BLOCK ...]            RW registers against their reset values (R5)
    profile save|apply|diff|check FILE [--blocks TX RX ...]   (C8, C12)
OSCILLOSCOPE RUNS (E7; needs numpy)
    scope-run eye|amp|lead|fs|ls [--folder DIR | --tek HOST] [--bw HZ] [--load 50] [--svg F]
                                       TX runs, the operator saves each acquisition as CSV
                                       into DIR; --tek: TDS7404 over LAN (VXI-11);
                                       PORT emu: a simulated scope
FUNCTIONS (section 3 of SOFTWARE_PLAN.md; results as JSON / CSV in --out)
    functions                          list them with their parameters
    run ID [key=value ...]             e.g. run P5 step=100, run D9 dwell=0.2, run X-2
    preset NAME                        TX presets (T7)
    capture [--trig ...] [--pre 64] [-o cap.txt] [--decode]    RX capture (X4)
    tx-packet --template SOF | --token IN ADDR EP | --sof N | --data DATA0 HEX | --raw HEX
                                       build a packet with CRC (T2); with a PORT: load it
    proc NAME [--resume RUN.json] [--only STEP ...] [--stop-on-fail]   procedures (Q1)
    procedures                         list them
TWO BOARDS (section 3.8; PORT = board A, --peer PORT = board B; or PORT emu2 = two
emulated boards on one cable; or PORT map = the roles of boards.json)
    cable Y1..Y8 [--tx A|B] [key=value ...]     one cable test in one direction
    cable all [--tests Y1 Y4 ...] [--quick]     Y9: every test, both directions, one report
    identify A|B                       the TX LED of that board blinks (C11)
    boards [--map boards.json]         roles, USB locations, warnings (offline)
    boards assign A|B PORT [--serial ID]   remember the adapter's USB location for a role
OFFLINE
    boards [assign ...]                see TWO BOARDS
    ports [--all]                      USB serial adapters with type and USB location (C1)
    decode FILE [--expect test_packet|prbs7:N|HEX ...] [--speed HS|FS|LS]   decode a capture (X5, X7, X12)
    scope hs FILE.csv ... [--template 1] [--load 50] [--bw 2.5e9] [--svg eye.svg]   HS eye (E1, E3-E5)
    scope fsls FILE.csv [--speed FS|LS]   FS / LS edges, crossover, EOP (E6)
    scope study [--svg-dir DIR]        what different scopes would report (needs numpy)
    scope compare REF.csv B.csv [--svg overlay.svg]   eyes against each other (E8); a
                                       Transmitter/sim wave.txt works too (near end)
    serve-emu [--tcp 5555] [--sw N]    run an emulated board as a TCP server (real time)

Examples:
    python3 afebench_cli.py emu:3 set CTRL.CDR_EN=1 DACA=2650 --verify
    python3 afebench_cli.py COM7 --serial AIO-001 run D5
    python3 afebench_cli.py emu proc board_bringup
"""
import argparse
import ast
import json
import os
import re
import sys

from afebench import bench as bench_mod
from afebench import blocks, cable, cross, general, procedure, regmap, rxdecode, sweeps, usb
from afebench.protocol import Link, LinkError
from afebench.session import Cancelled, ConsoleOperator, EmulatorOperator, Session
from afebench.transport import EmulatorTransport, RecordingTransport, SerialTransport, TcpTransport

# section-3 function ID -> (callable, title).  Parameters: the callable's keywords.
FUNCTIONS = {
    "T3": (sweeps.tx_dac, "TX amplitude: amp=0..15 or DAC override code= (expert=True: full range)"),
    "T7": (sweeps.tx_preset, "TX preset (name=...)"),
    "T8": (sweeps.tx_amp_steps, "TX_AMP steps with [M] readings"),
    "X4": (sweeps.rx_capture_decode, "RX capture + decode + compare + digital eye (X4, X5, X7, X12)"),
    "X8": (sweeps.rx_counter_rates, "SQ_CNT / DC_CNT rates"),
    "X9": (sweeps.squelch_sweep, "squelch sweep -> scale factor"),
    "X10": (sweeps.disc_sweep, "disconnect sweep -> scale factor"),
    "X-1": (cross.loopback, "TX -> line -> RX loopback, TAP_S sweep"),
    "X-1T": (sweeps.rx_tap_sweep, "TAP_S sweep only"),
    "X-2": (cross.squelch_matrix, "squelch / disconnect calibration matrix"),
    "X-3": (cross.tx_rx_cdr, "TX -> RX -> CDR"),
    "X-4": (cross.pll_cdr, "PLL -> CDR coarse"),
    "P5": (sweeps.pll_vco_curve, "VCO tuning curve"),
    "P6": (sweeps.pll_lock_stats, "lock time statistics"),
    "P7": (sweeps.pll_reference_cases, "reference cases 24 / 19.2 / 26 MHz"),
    "P8": (sweeps.pll_phase_stats, "restart phase statistics"),
    "P9": (sweeps.pll_stability, "frequency stability"),
    "D5": (sweeps.cdr_freq_cal, "CDR frequency calibration"),
    "D6": (sweeps.cdr_tuning_curve, "CDR tuning curve (what=coarse|va)"),
    "D7": (sweeps.cdr_packet_test, "packet lock test"),
    "D8": (sweeps.cdr_ber, "BER test"),
    "D9": (sweeps.cdr_bathtub, "bathtub / eye scan"),
    "R5": (lambda s, names=None: procedure.ACTIONS["reset_check"](s, names), "reset values"),
}
NO_PORT = ("ports", "functions", "procedures", "decode", "tx-packet-offline", "boards", "scope")
BOARDS_JSON = "boards.json"


def open_transport(port, baud):
    if port == "emu" or port.startswith("emu:"):
        from afebench.emulator import AioBoard
        sw = int(port.split(":")[1]) if ":" in port else 0
        return EmulatorTransport(AioBoard(sw=sw), baud=baud)
    if port.startswith("tcp:"):
        _, host, p = port.split(":")
        return TcpTransport(host, int(p), baud=baud)
    return SerialTransport(port, baud)


def parse_value(f, text):
    if f is not None and f.enum and not text.lstrip("-").isdigit() and not text.lower().startswith("0x"):
        return f.code(text.upper())
    return int(text, 0)


def parse_assignments(rb, items):
    """['CTRL.CDR_EN=1', 'DACA=2650'] -> [(reg, {field: v} | int)] (fields of one register merged)"""
    out = {}
    order = []
    for it in items:
        if "=" not in it:
            raise SystemExit("expected REG=VALUE or REG.FIELD=VALUE, got %r" % it)
        lhs, val = it.split("=", 1)
        if "." in lhs:
            reg, fname = lhs.upper().split(".", 1)
            r = rb.reg(reg)
            f = r.field(fname)
            out.setdefault(reg, {})
            if not isinstance(out[reg], dict):
                raise SystemExit("%s set as a whole and by field" % reg)
            out[reg][fname] = parse_value(f, val)
        else:
            reg = lhs.upper()
            r = rb.reg(reg)
            f = r.fields[0] if len(r.fields) == 1 else None
            out[reg] = parse_value(f, val)
        if reg not in order:
            order.append(reg)
    return [(k, out[k]) for k in order]


def fmt_regs(drv):
    lines = []
    vals = drv.read()
    for r in drv.rb.registers:
        if r.access == "wo":
            lines.append("%02Xh %-10s  (write-only)" % (r.addr, r.name))
            continue
        v = vals[r.name]
        fs = []
        for f in r.fields:
            if len(r.fields) == 1 and f.name == r.name and not f.enum:
                continue
            raw = f.get(v)
            txt = f.label(raw) if f.enum else str(raw)
            if f.unit and f.scale != 1.0 or f.offset:
                txt += " (%.4g %s)" % (f.to_unit(raw), f.unit)
            fs.append("%s=%s" % (f.name, txt))
        w = r.nbytes * 2
        lines.append("%02Xh %-10s %s%*s %s" % (r.addr, r.name, ("%0*X" % (w, v)).rjust(8), 1, "", " ".join(fs)))
    return "\n".join(lines)


def cmd_raw(link, frames):
    for fr in frames:
        tok = fr.split()
        op = tok[0].upper()
        nums = [int(x, 16) for x in tok[1:]]
        if op == "W" and len(nums) == 2:
            link.write_raw(nums[0], nums[1])
            print("W %02X %02X" % tuple(nums))
        elif op == "R" and len(nums) == 1:
            link.t.write(bytes([0x52, nums[0]]))
            got = link.t.read(1, 0.2)
            print("R %02X -> %s" % (nums[0], got.hex().upper() or "(no reply)"))
        elif op == "D" and len(nums) == 2:
            ws = link.dump(nums[0], nums[1])
            print("D %X %X -> %s" % (nums[0], nums[1], " ".join("%08X" % x for x in ws)))
        else:
            raise SystemExit("raw frame %r: use 'W aa dd', 'R aa', 'D off n' (hex)" % fr)


def serve_emu(port, sw, baud):
    """emulated board on TCP, real time (for GUI work and remote tests)"""
    import socket
    import time
    from afebench.emulator import AioBoard
    from afebench.transport import RealClock
    board = AioBoard(sw=sw, baud=baud)
    board.clock = RealClock()
    srv = socket.create_server(("127.0.0.1", port))
    print("emulated board (SW1:SW0 = %d%d) on tcp:127.0.0.1:%d, Ctrl+C to stop" % (sw >> 1, sw & 1, port))
    while True:
        conn, addr = srv.accept()
        conn.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        print("client", addr)
        t_line = time.monotonic()
        with conn:
            while True:
                data = conn.recv(4096)
                if not data:
                    break
                out = bytearray()
                for b in data:                       # bytes arrive at the UART byte rate, not all at once
                    t_line = max(time.monotonic(), t_line + board.bt)
                    out += bytes(x for _, x in board.rx_byte(b, t_line))
                if out:
                    conn.sendall(out)


def parse_kv(items):
    """['step=100', 'amps=(0,8)', 'what=va'] -> kwargs (Python literals, else strings)"""
    out = {}
    for it in items:
        if "=" not in it:
            raise SystemExit("parameters are key=value, got %r" % it)
        k, v = it.split("=", 1)
        m = re.fullmatch(r"range\((\d+)(?:,\s*(\d+))?(?:,\s*(\d+))?\)", v.replace(" ", ""))
        if m:
            nums = [int(x) for x in m.groups() if x is not None]
            out[k] = list(range(*nums))
            continue
        try:
            out[k] = ast.literal_eval(v)
        except (ValueError, SyntaxError):
            out[k] = v
    return out


def func_params(fn):
    import inspect
    try:
        sig = inspect.signature(fn)
    except (TypeError, ValueError):
        return ""
    return " ".join("%s=%r" % (k, p.default) for k, p in list(sig.parameters.items())[1:]
                    if p.default is not inspect.Parameter.empty)


def build_packet(a):
    if a.template:
        return usb.TEMPLATES[a.template.upper()]()
    if a.token:
        return usb.token(a.token[0].upper(), int(a.token[1], 0), int(a.token[2], 0))
    if a.sof is not None:
        return usb.sof(a.sof)
    if a.data:
        return usb.data(a.data[0].upper(), bytes.fromhex(a.data[1]) if len(a.data) > 1 else b"")
    if a.raw:
        return bytes.fromhex(a.raw)
    raise SystemExit("tx-packet: --template, --token, --sof, --data or --raw")


def scope_cmd(argv):
    """oscilloscope files (SOFTWARE_PLAN.md 3.10)"""
    try:
        from afebench.scope import draw, fsls, hs, runs, study, waveform
    except ImportError as e:
        raise SystemExit("the scope module needs numpy (pip install numpy): %s" % e)
    ap = argparse.ArgumentParser(prog="afebench_cli.py scope")
    sub = ap.add_subparsers(dest="what", required=True)
    for name in ("hs", "fsls"):
        p = sub.add_parser(name)
        p.add_argument("files", nargs="+" if name == "hs" else 1)
        p.add_argument("--dp", help="channel name of D+ (default: first)")
        p.add_argument("--dm", help="channel name of D- (default: second)")
        p.add_argument("--skew-ps", type=float, default=0.0, help="D- arrives this much later than D+ (fixture, cables)")
        p.add_argument("--board", default=None, help="board serial number")
        if name == "hs":
            p.add_argument("--diff", help="channel of a differential probe")
            p.add_argument("--template", default="1", choices=sorted(hs.masks()))
            p.add_argument("--load", type=float, help="scope input resistance per wire when it is the far-end load, e.g. 50")
            p.add_argument("--bw", type=float, help="scope + probe bandwidth in Hz")
            p.add_argument("--svg", help="write the eye diagram")
        else:
            p.add_argument("--speed", choices=("FS", "LS"), default="FS")
    p = sub.add_parser("compare")
    p.add_argument("files", nargs="+")
    p.add_argument("--template", default="1", choices=sorted(hs.masks()))
    p.add_argument("--load", type=float, help="scope input resistance per wire (not applied to wave.txt)")
    p.add_argument("--svg", help="write the first two eyes as an overlay (blue, orange)")
    p = sub.add_parser("study")
    p.add_argument("--svg-dir")
    for q in sub.choices.values():
        q.add_argument("--out", help="results directory (JSON / CSV)")
        q.add_argument("--json", action="store_true")
    a = ap.parse_args(argv)
    if a.what == "study":
        r, eyes = study.run()
        if a.svg_dir:
            os.makedirs(a.svg_dir, exist_ok=True)
            for s, pks in eyes.items():
                with open(os.path.join(a.svg_dir, re.sub(r"\W+", "_", s) + ".svg"), "w", encoding="utf-8") as f:
                    f.write(draw.eye_svg(pks, 1, s))
    elif a.what == "compare":
        try:
            eyes = []
            for x in a.files:
                if os.path.basename(x) == "wave.txt":
                    name = os.path.basename(os.path.dirname(os.path.abspath(x)))
                    eyes.append((name, hs.packets(waveform.load_spice(x, "np", "nm"))))
                else:
                    k = hs.load_factor(a.load) if a.load else 1.0
                    eyes.append((os.path.basename(x), hs.packets(waveform.load_csv(x).scaled(k))))
        except (waveform.WaveformError, OSError, ValueError) as e:
            raise SystemExit("scope: %s" % e)
        r = runs.compare(eyes, a.template)
        if a.svg and len(eyes) > 1 and eyes[0][1] and eyes[1][1]:
            with open(a.svg, "w", encoding="utf-8") as f:
                f.write(draw.eye_svg(eyes[0][1], a.template, "%s (blue), %s (orange)" % (eyes[0][0], eyes[1][0]),
                                     second=eyes[1][1]))
    else:
        try:
            wfs = [waveform.load_csv(x) for x in a.files]
            if a.skew_ps:
                wfs = [w.deskewed(a.dm or list(w.ch)[1], a.skew_ps * 1e-12) if len(w.ch) > 1 else w for w in wfs]
            if a.what == "hs":
                r, pks = hs.analyse(wfs, a.template, a.load, a.bw, board=a.board, dp=a.dp, dm=a.dm, diff=a.diff)
                if a.svg and pks:
                    with open(a.svg, "w", encoding="utf-8") as f:
                        f.write(draw.eye_svg(pks, a.template, "HS eye %s" % (a.board or "")))
            else:
                r = fsls.analyse(wfs[0], a.speed, board=a.board, dp=a.dp, dm=a.dm)
        except (waveform.WaveformError, OSError, KeyError) as e:
            raise SystemExit("scope: %s" % e)
    if a.out:
        r.save(a.out)
    if a.json:
        print(json.dumps(r.to_dict(), indent=1))
        return 0 if r.passed else 1
    print(r.summary())
    if r.rows:
        print("  " + "  ".join("%13s" % c for c in r.columns))
        for row in r.rows:
            print("  " + "  ".join("%13s" % ("%.1f" % v if isinstance(v, float) else v) for v in row))
    return 0 if r.passed else 1


def cmd_scope_run(sess, a):
    """E7 on a connected board"""
    try:
        from afebench.scope import draw, driver, runs, tek, waveform
    except ImportError as e:
        raise SystemExit("the scope module needs numpy (pip install numpy): %s" % e)
    t = sess.link.t
    t = getattr(t, "inner", t)                             # --log wraps the transport
    if a.tek:
        try:
            scope = tek.connect(a.tek, a.tek_device, channels=tuple(a.tek_channels), bandwidth=a.bw, load_ohm=a.load,
                                diff=a.tek_diff)
        except (waveform.WaveformError, ValueError) as e:
            raise SystemExit(str(e))
    elif a.folder:
        if not os.path.isdir(a.folder):
            raise SystemExit("scope: no folder %s" % a.folder)
        scope = driver.FolderScope(a.folder, ConsoleOperator(), a.bw, a.load)
    elif isinstance(t, EmulatorTransport):
        scope = driver.SimScope(t.board)
    else:
        raise SystemExit("scope-run on a real board needs --tek HOST or --folder DIR")
    n = {} if a.n is None else {"acquisitions": a.n}
    try:
        if a.what == "eye":
            r, pks = runs.eye(sess, scope, **n)
            if a.svg and pks:
                with open(a.svg, "w", encoding="utf-8") as f:
                    f.write(draw.eye_svg(pks, 1, "HS eye %s" % sess.board_label))
            return r
        if a.what == "amp":
            return runs.amp_sweep(sess, scope, **n)
        if a.what == "lead":
            return runs.lead_lag_sweep(sess, scope, **n)
        return runs.fsls_run(sess, scope, a.what.upper())
    except waveform.WaveformError as e:
        raise SystemExit("scope: %s" % e)
    finally:
        scope.close()


def offline(argv):
    """commands without a port: ports, functions, procedures, decode, tx-packet"""
    cmd = argv[0]
    if cmd == "scope":
        return scope_cmd(argv[1:])
    if cmd == "ports":
        ps = general.list_ports()
        if "--all" not in argv:
            ps = [x for x in ps if x["vid"]]                  # USB adapters only
        if not ps:
            print("no serial ports (or pyserial missing: pip install pyserial)")
        for x in ps:
            print("%-14s %-7s %04X:%04X  location %-12s %s" % (x["device"], x["adapter"], x["vid"] or 0, x["pid"] or 0,
                                                             x["location"] or "-", x["description"]))
        return 0
    if cmd == "boards":
        ap = argparse.ArgumentParser(prog="afebench_cli.py boards")
        ap.add_argument("action", nargs="?", choices=("show", "assign"), default="show")
        ap.add_argument("role", nargs="?", choices=("A", "B"))
        ap.add_argument("port", nargs="?")
        ap.add_argument("--serial")
        ap.add_argument("--map", default=BOARDS_JSON)
        a = ap.parse_args(argv[1:])
        bm = bench_mod.BoardMap(a.map)
        ports = general.list_ports()
        if a.action == "assign":
            if not (a.role and a.port):
                raise SystemExit("boards assign A|B PORT [--serial ID]")
            loc = next((p["location"] for p in ports if p["device"] == a.port), None)
            bm.assign(a.role, a.port, loc, a.serial)
            print("board %s = %s (USB location %s, serial %s) -> %s" % (a.role, a.port, loc or "unknown",
                                                                     a.serial or "-", a.map))
            if loc is None:
                print("warning: no USB location for %s: the role follows the port name only" % a.port)
            return 0
        if not bm.roles:
            print("no roles in %s: afebench_cli.py boards assign A COM7 --serial AIO-001" % a.map)
            return 0
        found, warn = bm.resolve(ports)
        for role, d in sorted(bm.roles.items()):
            print("board %s: serial %-10s location %-12s port %-10s now %s" % (
                role, d.get("serial") or "-", d.get("location") or "-", d.get("port"), found.get(role, "absent")))
        for w in warn:
            print("warning: " + w)
        return 1 if warn else 0
    if cmd == "functions":
        for k, (fn, title) in FUNCTIONS.items():
            print("%-5s %s\n      %s" % (k, title, func_params(fn)))
        return 0
    if cmd == "procedures":
        for pid in procedure.available():
            p = procedure.load(pid)
            print("%-15s %-40s %d steps  (%s)" % (pid, p["title"], len(p["steps"]), p["src"]))
        return 0
    if cmd == "decode":
        ap = argparse.ArgumentParser(prog="afebench_cli.py decode")
        ap.add_argument("file")
        ap.add_argument("--expect", nargs="*")
        ap.add_argument("--json", action="store_true")
        ap.add_argument("--speed", choices=("HS", "FS", "LS"), help="default: the capture header, else HS")
        a = ap.parse_args(argv[1:])
        words, meta = rxdecode.load(a.file)
        speed = a.speed or meta.get("speed", "HS")
        if speed == "HS":
            res = rxdecode.analyse(words, meta)
            out = dict(packets=res, eye=rxdecode.digital_eye(words, meta), interleave=rxdecode.interleave(words, meta))
        else:
            res = rxdecode.analyse_fsls(words, meta, speed)
            out = dict(packets=res)
        if a.expect:
            exp = a.expect[0] if len(a.expect) == 1 and not all(c in "0123456789abcdefABCDEF" for c in a.expect[0]) \
                else a.expect
            if exp == "test_packet":
                exp = [usb.TEST_PACKET]
            elif isinstance(exp, str) and exp.startswith("prbs7:"):
                exp = [usb.prbs7_packet(int(exp[6:]))]
            else:
                exp = [bytes.fromhex(x) for x in exp]
            out["compare"] = rxdecode.compare(res, exp)
        if a.json:
            print(json.dumps(out, indent=1))
            return 0
        for r in res:
            b = r["bytes"]
            print("%9.2f ns  %-6s %-18s %4s bytes  t_on %s ns  t_off %s ns  %s" % (
                r["t_ns"], r["pid"], r["status"], len(b) if b else "-", r["t_on_ns"], r["t_off_ns"],
                " ".join(b[:8]) + (" ..." if b and len(b) > 8 else "") if b else ""))
        if speed != "HS":
            rates = [r["rate_mbps"] for r in res if r.get("rate_mbps")]
            if rates:
                print("%s bit rate from the edges: %.4f Mb/s" % (speed, sum(rates) / len(rates)))
        else:
            e, il = out["eye"], out["interleave"]
            print("digital eye: %s edges, p-p %s ps, rms %s ps;  interleave: odd fraction %s, skew %s ps" % (
                e["edges"], e["pp_ps"], e["rms_ps"], il["odd_fraction"], il["skew_ps"]))
        if "compare" in out:
            c = out["compare"]
            print("compare: %d of %d decoded packets match, %d bit errors, expected in order: %s" % (
                c["found"], c["decoded"], c["bit_errors"], c["in_order"]))
            return 0 if c["in_order"] and c["bit_errors"] == 0 else 1
        return 0
    return None


def main(argv=None):
    argv = list(sys.argv[1:] if argv is None else argv)
    if argv and argv[0] in NO_PORT:
        return offline(argv)
    if len(argv) >= 2 and argv[0] in ("-", "none") and argv[1] == "tx-packet":
        argv[0] = "none"
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("port")
    ap.add_argument("--baud", type=int, default=regmap.PROTOCOL["baud"])
    ap.add_argument("--block", help="wait until the switches select this block (TX, RX, PLL, CDR)")
    ap.add_argument("--serial", default=None, help="board serial number (results, calibration)")
    ap.add_argument("--out", default="results", help="results directory")
    ap.add_argument("--operator", choices=("auto", "console"), default="auto",
                    help="auto: emulator answers guided steps (emu ports), console: ask")
    ap.add_argument("--log", help="write the decoded transcript (C9) to this file")
    ap.add_argument("--json", action="store_true", help="machine-readable output")
    ap.add_argument("--peer", help="board B's port (two-board commands)")
    ap.add_argument("--peer-serial", default=None, help="board B's serial number")
    ap.add_argument("--map", default=BOARDS_JSON, help="role map for PORT map")
    ap.add_argument("--cable-name", default="", help="cable type / length for the report, e.g. 'USB-C 1 m'")
    sp = ap.add_subparsers(dest="cmd", required=True)
    sp.add_parser("id")
    p = sp.add_parser("select")
    p.add_argument("target", type=str.upper, choices=["TX", "RX", "PLL", "CDR", "SWITCHES"])
    s = sp.add_parser("link-check")
    s.add_argument("-n", type=int, default=1000)
    sp.add_parser("status")
    sp.add_parser("regs")
    s = sp.add_parser("set")
    s.add_argument("assign", nargs="+")
    s.add_argument("--verify", action="store_true")
    s = sp.add_parser("pulse")
    s.add_argument("what")
    s = sp.add_parser("raw")
    s.add_argument("frames", nargs="+")
    s = sp.add_parser("watch")
    s.add_argument("regs", nargs="*")
    s.add_argument("--interval", type=float, default=0.2)
    s.add_argument("-n", type=int, default=0, help="number of polls (0: until Ctrl+C)")
    s = sp.add_parser("reset-check")
    s.add_argument("blocks", nargs="*")
    s = sp.add_parser("profile")
    s.add_argument("action", choices=("save", "apply", "diff", "check"))
    s.add_argument("file")
    s.add_argument("--blocks", nargs="+", default=["TX", "RX", "PLL", "CDR"])
    s = sp.add_parser("run")
    s.add_argument("func")
    s.add_argument("params", nargs="*")
    s = sp.add_parser("scope-run")
    s.add_argument("what", choices=("eye", "amp", "lead", "fs", "ls"))
    g = s.add_mutually_exclusive_group()
    g.add_argument("--folder", help="the operator saves each acquisition as CSV here")
    g.add_argument("--tek", metavar="HOST", help="Tektronix TDS7404 at this address (VXI-11)")
    s.add_argument("--tek-device", default="inst0", help="VXI-11 device name of the scope")
    s.add_argument("--tek-channels", type=int, nargs=2, default=[1, 2], metavar=("DP", "DM"))
    s.add_argument("--tek-diff", type=int, metavar="CH", help="channel of a differential probe (P7350): used for HS")
    s.add_argument("--bw", type=float, help="scope + probe bandwidth in Hz")
    s.add_argument("--load", type=float, help="scope input resistance per wire when it is the far-end load")
    s.add_argument("--svg")
    s.add_argument("-n", type=int, help="acquisitions per point")
    s = sp.add_parser("preset")
    s.add_argument("name", choices=blocks.TxDriver.PRESETS)
    s = sp.add_parser("capture")
    s.add_argument("--trig", default="SQUELCH_FALL")
    s.add_argument("--pre", type=int, default=64)
    s.add_argument("--timeout", type=float, default=10.0)
    s.add_argument("-o", "--out-file", dest="out_file", default="capture.txt")
    s.add_argument("--no-verify", action="store_true")
    s.add_argument("--decode", action="store_true")
    s = sp.add_parser("tx-packet")
    s.add_argument("--template", choices=sorted(usb.TEMPLATES))
    s.add_argument("--token", nargs=3, metavar=("PID", "ADDR", "EP"))
    s.add_argument("--sof", type=lambda x: int(x, 0))
    s.add_argument("--data", nargs="+", metavar=("PID", "HEX"))
    s.add_argument("--raw")
    s = sp.add_parser("proc")
    s.add_argument("name")
    s.add_argument("--resume")
    s.add_argument("--only", nargs="+")
    s.add_argument("--stop-on-fail", action="store_true")
    s = sp.add_parser("cable")
    s.add_argument("test", help="Y1..Y8 or all")
    s.add_argument("params", nargs="*")
    s.add_argument("--tx", choices=("A", "B"), default="A", help="transmitting board")
    s.add_argument("--tests", nargs="+", default=["Y1", "Y2", "Y3", "Y4", "Y5", "Y6", "Y7"])
    s.add_argument("--quick", action="store_true", help="short dwell / duration settings")
    s = sp.add_parser("identify")
    s.add_argument("role", choices=("A", "B"))
    s = sp.add_parser("serve-emu")
    s.add_argument("--tcp", type=int, default=5555)
    s.add_argument("--sw", type=int, default=0)
    a = ap.parse_args(argv)

    if a.cmd == "serve-emu":
        serve_emu(a.tcp, a.sw, a.baud)
        return 0
    if a.cmd == "tx-packet" and a.port == "none":
        pkt = build_packet(a)
        print("%s  %s  (%d bytes)" % (pkt.hex(" ").upper(), usb.check(pkt), len(pkt)))
        return 0

    if a.cmd in ("cable", "identify"):
        return two_boards(a)

    t = open_transport(a.port, a.baud)
    rec = None
    if a.log:
        rec = t = RecordingTransport(t)
    link = Link(t)
    board = getattr(getattr(t, "inner", t), "board", None)
    if board is not None and a.operator == "auto":
        op = EmulatorOperator(board)
    else:
        op = ConsoleOperator()
    serial_no = a.serial or ("EMU" if board is not None else "A")
    sess = Session(link, op, serial=serial_no, outdir=a.out)
    rc = 0
    try:
        if a.block:
            drv = sess.block(a.block.upper())
        else:
            drv = sess.driver(sess.current())
        out = None
        if a.cmd == "id":
            out = {"block": drv.NAME, "letter": drv.rb.letter, "sw": "%d%d" % (drv.rb.sw >> 1, drv.rb.sw & 1)}
        elif a.cmd == "select":
            if a.target == "SWITCHES":
                link.select_release()
                link.clock.sleep(0.002)
            elif not link.select(regmap.BLOCKS[a.target]):
                print("no select over the UART (older bitstream?): set SW1:SW0", file=sys.stderr)
                rc = 1
            out = {"block": sess.current()}
        elif a.cmd == "link-check":
            out = link.link_check(a.n)
        elif a.cmd == "status":
            out = drv.summary()
        elif a.cmd == "regs":
            print(fmt_regs(drv))
        elif a.cmd == "set":
            for reg, v in parse_assignments(drv.rb, a.assign):
                if isinstance(v, dict):
                    drv.set(verify=a.verify, **{reg: v})
                else:
                    drv.write(reg, v, verify=a.verify)
            print(fmt_regs(drv))
        elif a.cmd == "pulse":
            reg, f = a.what.upper().split(".")
            drv.pulse(reg, f)
            print("pulsed %s.%s.%s" % (drv.NAME, reg, f))
        elif a.cmd == "raw":
            cmd_raw(link, a.frames)
        elif a.cmd == "watch":
            cmd_watch(sess, drv, a)
        elif a.cmd == "reset-check":
            d = general.reset_check(sess, [b.upper() for b in a.blocks] or None)
            out = {k: {r: "%Xh (reset %Xh)" % (c, w) for r, c, w in v} or "all at reset" for k, v in d.items()}
        elif a.cmd == "profile":
            out = cmd_profile(sess, a)
        elif a.cmd == "run":
            fid = a.func.upper()
            if fid not in FUNCTIONS:
                raise SystemExit("unknown function %s; see: afebench_cli.py functions" % a.func)
            res = FUNCTIONS[fid][0](sess, **parse_kv(a.params))
            path = sess.finish(res)
            print(json.dumps(res.to_dict(), indent=1) if a.json else res.summary())
            print("-> %s" % path, file=sys.stderr)
            rc = 1 if res.verdict == "fail" else 0
        elif a.cmd == "scope-run":
            res = cmd_scope_run(sess, a)
            path = sess.finish(res)
            print(json.dumps(res.to_dict(), indent=1) if a.json else res.summary())
            print("-> %s" % path, file=sys.stderr)
            rc = 1 if res.verdict == "fail" else 0
        elif a.cmd == "preset":
            sweeps.tx_preset(sess, a.name)
            print("TX preset %s" % a.name)
        elif a.cmd == "capture":
            rx = sess.block("RX")
            words, meta = rx.capture(a.trig, a.pre, a.timeout, verify=not a.no_verify)
            rxdecode.save(a.out_file, words, dict(tap_m=meta["tap_m"], tap_s=meta["tap_s"], pre=a.pre, trig=a.trig))
            out = {"words": len(words), "file": a.out_file, **meta}
            if a.decode:
                res = rxdecode.analyse(words, meta)
                out["packets"] = ["%s %s" % (r["pid"], r["status"]) for r in res]
        elif a.cmd == "tx-packet":
            pkt = build_packet(a)
            tx = sess.block("TX")
            tx.load_buffer(pkt)
            tx.write("LEN", len(pkt))
            print("%s  %s  -> TX user buffer, LEN %d" % (pkt.hex(" ").upper(), usb.check(pkt), len(pkt)))
        elif a.cmd == "proc":
            run = procedure.Runner(sess).run(a.name, resume=a.resume, only=a.only, stop_on_fail=a.stop_on_fail,
                                             progress=lambda st: print("-- %s: %s" % (st["id"], st.get("title", "")),
                                                                       file=sys.stderr))
            print(run.summary())
            print("-> %s" % run.path, file=sys.stderr)
            rc = 1 if run.verdict == "fail" else 0
        if out is not None:
            print(json.dumps(out, indent=1, default=str) if a.json else _pretty(out))
        return rc
    except LinkError as e:
        print("link error: %s" % e, file=sys.stderr)
        return 2
    except Cancelled as e:
        print("cancelled: %s" % e, file=sys.stderr)
        return 3
    except TimeoutError as e:
        print("timeout: %s" % e, file=sys.stderr)
        return 2
    finally:
        if rec is not None:
            with open(a.log, "w") as f:
                f.write("\n".join(general.decode_log(rec.events)) + "\n")
            rec.save(os.path.splitext(a.log)[0] + ".transcript.json", meta=dict(port=a.port))
        t.close()


def open_bench(a):
    """-> Bench for PORT (A) and --peer (B), PORT emu2 or PORT map"""
    if a.port == "emu2":
        b, _, _ = bench_mod.emulated(outdir=a.out, caldir="")
        b.cable["name"] = a.cable_name or b.cable["name"]
        return b
    if a.port == "map":
        found, warn = bench_mod.BoardMap(a.map).resolve(general.list_ports())
        for w in warn:
            print("warning: " + w, file=sys.stderr)
        if set(found) != {"A", "B"}:
            raise SystemExit("%s does not give both roles; afebench_cli.py boards" % a.map)
        roles = bench_mod.BoardMap(a.map).roles
        ports = {r: (found[r], roles[r].get("serial") or r) for r in ("A", "B")}
    else:
        if not a.peer:
            raise SystemExit("two-board commands need --peer PORT (board B), or PORT emu2 / map")
        ports = {"A": (a.port, a.serial or "A"), "B": (a.peer, a.peer_serial or "B")}
    op = ConsoleOperator()
    ss = {}
    for r, (port, serial) in ports.items():
        ss[r] = Session(Link(open_transport(port, a.baud)), op, serial=serial, outdir=a.out)
    return bench_mod.Bench(ss["A"], ss["B"], cable=dict(name=a.cable_name))


def two_boards(a):
    b = open_bench(a)
    try:
        if a.cmd == "identify":
            ok = b.identify(a.role)
            print("board %s (%s): %s" % (a.role, b[a.role].serial, "confirmed" if ok else "NOT confirmed"))
            return 0 if ok else 1
        if a.test.lower() == "all":
            params = dict(cable.QUICK) if a.quick else {}
            runs = cable.run_all(b, tests=[t.upper() for t in a.tests], params=params,
                                 progress=lambda tid, d: print("-- %s %s" % (tid, d), file=sys.stderr))
            path, text = cable.report(b, runs, a.out)
            print(text)
            print("-> %s" % path, file=sys.stderr)
            return 1 if any(r.verdict == "fail" for _, _, r in runs) else 0
        tid = a.test.upper()
        if tid not in cable.TESTS:
            raise SystemExit("unknown cable test %s (Y1..Y8, all)" % a.test)
        kw = dict(cable.QUICK.get(tid, {})) if a.quick else {}
        kw.update(parse_kv(a.params))
        res = cable.TESTS[tid][0](b, tx=a.tx, **kw)
        path = res_session(b, tid, a.tx).finish(res)
        print(json.dumps(res.to_dict(), indent=1) if a.json else res.summary())
        print("-> %s" % path, file=sys.stderr)
        return 1 if res.verdict == "fail" else 0
    except LinkError as e:
        print("link error: %s" % e, file=sys.stderr)
        return 2
    except Cancelled as e:
        print("cancelled: %s (both TX set idle)" % e, file=sys.stderr)
        return 3
    finally:
        try:
            b.all_idle()
        except Exception:                   # noqa: BLE001 - best effort on the abort path
            pass
        for s in b.s.values():
            s.link.t.close()


def res_session(b, tid, tx):
    """the session a cable result belongs to: the receiving board (Y7: the host = tx)"""
    return b[tx] if tid == "Y7" else b[b.other(tx)]


def cmd_watch(sess, drv, a):
    import time as _time
    names = [r.upper() for r in a.regs] or ["STATUS"]
    last = None
    k = 0
    while a.n == 0 or k < a.n:
        try:
            v = drv.read(*names)
            blk = drv.NAME
        except LinkError:
            blk = sess.current()
            print("%s block changed to %s" % (_time.strftime("%H:%M:%S"), blk))
            drv = sess.driver(blk)
            names = [n for n in names if n in [r.name for r in drv.rb.registers]] or ["STATUS"]
            last = None
            continue
        line = []
        for n in names:
            mark = "*" if last is not None and last.get(n) != v[n] else " "
            line.append("%s%s=%X" % (mark, n, v[n]))
        print("%s %s  %s" % (_time.strftime("%H:%M:%S"), blk, "  ".join(line)))
        last = v
        k += 1
        sess.clock.sleep(a.interval)


def cmd_profile(sess, a):
    if a.action == "save":
        p = general.save_profile(sess, [b.upper() for b in a.blocks], a.file)
        return {"saved": a.file, "blocks": {k: len(v) for k, v in p["blocks"].items()}}
    prof = general.load_profile(a.file)
    if a.action == "diff":
        d = general.diff_profile(sess, prof)
    elif a.action == "apply":
        d = general.apply_profile(sess, prof)
    else:
        d = general.integrity_check(sess, prof, list(prof["blocks"]))
    return {k: ({r: "%Xh -> %Xh" % (c, w) for r, c, w in v} if v else "equal") for k, v in d.items()}


def _pretty(d, ind=0):
    lines = []
    for k, v in d.items():
        if isinstance(v, dict):
            lines.append(" " * ind + "%s:" % k)
            lines.append(_pretty(v, ind + 2))
        else:
            lines.append(" " * ind + "%s: %s" % (k, v))
    return "\n".join(lines)


if __name__ == "__main__":
    sys.exit(main())

#!/usr/bin/env python3
"""afebench_cli.py - command-line front end of the AFE Test Bench prototype (S1)

    python3 afebench_cli.py PORT COMMAND [args]

PORT:   COM7 | /dev/ttyUSB0          serial (CH340 / FTDI), --baud (921600)
        tcp:HOST:PORT                 raw TCP (e.g. the emulator server below)
        emu | emu:N                   in-process emulator, SW1:SW0 = N (0 TX .. 3 CDR)

COMMANDS (the block the switches select answers; --block NAME waits for it):
    id                                 which block is on the UART
    link-check [-n 1000]               round trip, batch speed, read errors (C7)
    status                             decoded status of the selected block
    regs                               every register with its fields
    set REG=VALUE | REG.FIELD=VALUE ...    values: 123, 0x7B, enum names (CSRC=DAC_B);
                                       several fields of one register in one RMW; --verify
    pulse REG.FIELD                    e.g. CTRL.CLR (CDR), TRIG.ARM (RX)
    raw "W 0D 02" "R 0E" "D 0 16"      raw frames (hex, as in the board docs)
    capture [--trig SQUELCH_FALL] [--pre 64] [-o cap.txt] [--no-verify]
                                       RX capture -> rx_decode.py text format
    serve-emu [--tcp 5555] [--sw N]    run an emulated board as a TCP server (real time)

Examples:
    python3 afebench_cli.py emu:3 set CTRL.CDR_EN=1 DACA=2650 --verify
    python3 afebench_cli.py COM7 --block RX capture -o cap.txt
"""
import argparse
import json
import sys

from afebench import blocks, regmap
from afebench.protocol import Link, LinkError
from afebench.transport import EmulatorTransport, SerialTransport, TcpTransport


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
        with conn:
            while True:
                data = conn.recv(4096)
                if not data:
                    break
                out = bytearray()
                for b in data:
                    out += bytes(x for _, x in board.rx_byte(b, time.monotonic()))
                if out:
                    conn.sendall(out)


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("port")
    ap.add_argument("--baud", type=int, default=regmap.PROTOCOL["baud"])
    ap.add_argument("--block", help="wait until the switches select this block (TX, RX, PLL, CDR)")
    ap.add_argument("--json", action="store_true", help="machine-readable output")
    sp = ap.add_subparsers(dest="cmd", required=True)
    sp.add_parser("id")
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
    s = sp.add_parser("capture")
    s.add_argument("--trig", default="SQUELCH_FALL")
    s.add_argument("--pre", type=int, default=64)
    s.add_argument("--timeout", type=float, default=10.0)
    s.add_argument("-o", "--out", default="capture.txt")
    s.add_argument("--no-verify", action="store_true")
    s = sp.add_parser("serve-emu")
    s.add_argument("--tcp", type=int, default=5555)
    s.add_argument("--sw", type=int, default=0)
    a = ap.parse_args(argv)

    if a.cmd == "serve-emu":
        serve_emu(a.tcp, a.sw, a.baud)
        return 0

    t = open_transport(a.port, a.baud)
    link = Link(t)
    try:
        if a.block:
            drv = blocks.wait_for_block(link, a.block.upper(), prompt=lambda m: print(m, file=sys.stderr))
        else:
            drv = blocks.driver_for(link)
        out = None
        if a.cmd == "id":
            out = {"block": drv.NAME, "letter": drv.rb.letter, "sw": "%d%d" % (drv.rb.sw >> 1, drv.rb.sw & 1)}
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
        elif a.cmd == "capture":
            if drv.NAME != "RX":
                raise SystemExit("capture needs the RX block (SW1:SW0 = 01, or --block RX)")
            words, meta = drv.capture(a.trig, a.pre, a.timeout, verify=not a.no_verify)
            with open(a.out, "w") as f:
                f.write("# tap_m=%d tap_s=%d pre=%d trig=%s\n" % (meta["tap_m"], meta["tap_s"], a.pre, a.trig))
                f.write("\n".join("%08X" % x for x in words) + "\n")
            out = {"words": len(words), "file": a.out, **meta}
        if out is not None:
            print(json.dumps(out, indent=1) if a.json else _pretty(out))
        return 0
    except LinkError as e:
        print("link error: %s" % e, file=sys.stderr)
        return 2
    finally:
        t.close()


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

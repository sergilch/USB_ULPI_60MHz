"""afebench.general - connection and register functions (SOFTWARE_PLAN.md 3.1, 3.2)

  C1  list_ports            COM ports with VID:PID, adapter kind, USB location path
  C8  save_profile / apply_profile   *.afeprofile (JSON): writable registers of one or
                            more blocks, applied with read-back verification and a diff
  R5  reset_check           every RW register against its documented reset value
  C12 integrity_check       every RW register against a profile / the driver shadow
  C9  decode_log            a recorded transcript (RecordingTransport) as readable lines
"""
import datetime
import json

from . import regmap

ADAPTERS = {0x1A86: "CH340", 0x0403: "FTDI", 0x10C4: "CP210x", 0x067B: "PL2303"}


# ====================================================================== C1
def list_ports():
    """[{device, description, vid, pid, adapter, location, serial}] (needs pyserial)"""
    try:
        from serial.tools import list_ports as lp
    except ImportError:
        return []
    out = []
    for p in lp.comports():
        out.append(dict(device=p.device, description=p.description, vid=p.vid, pid=p.pid,
                        adapter=ADAPTERS.get(p.vid, "?") if p.vid else "-", location=p.location,
                        serial=p.serial_number))
    return out


# ====================================================================== C8
def rw_registers(block):
    return [r for r in block.registers if r.access == "rw"]


def save_profile(session, names=("TX", "RX", "PLL", "CDR"), path=None, note=""):
    """reads the RW registers of each block (guided switches) -> dict (and file)"""
    prof = dict(kind="afeprofile", version=1, board=session.serial,
                t=datetime.datetime.now().astimezone().isoformat(timespec="seconds"), note=note, blocks={})
    for n in names:
        drv = session.block(n)
        regs = rw_registers(drv.rb)
        vals = drv.read(*[r.name for r in regs])
        prof["blocks"][n] = {r.name: r.rmw_base(vals[r.name]) for r in regs}
    if path:
        with open(path, "w") as f:
            json.dump(prof, f, indent=1)
    return prof


def load_profile(path):
    with open(path) as f:
        p = json.load(f)
    if p.get("kind") != "afeprofile":
        raise ValueError("%s is not an .afeprofile" % path)
    return p


def diff_profile(session, prof):
    """{block: [(reg, current, profile)]} for the registers that differ (no writes)"""
    out = {}
    for n, regs in prof["blocks"].items():
        drv = session.block(n)
        cur = drv.read(*regs)
        d = []
        for name, v in regs.items():
            r = drv.rb.reg(name)
            if r.readback(cur[name]) != r.readback(v):
                d.append((name, cur[name], v))
        out[n] = d
    return out


def apply_profile(session, prof, order=("PLL", "CDR", "RX", "TX")):
    """writes the differing registers with verification; TX last (it may start sending).
    Returns {block: [(reg, old, new)]}"""
    changes = diff_profile(session, prof)
    for n in [b for b in order if b in changes] + [b for b in changes if b not in order]:
        drv = session.block(n)
        for name, old, new in changes[n]:
            r = drv.rb.reg(name)
            if r.name == "CTRL" and n == "TX":
                continue                       # GO last
            drv.write(name, new, verify=True)
        for name, old, new in changes[n]:
            if name == "CTRL" and n == "TX":
                drv.write(name, new & ~1, verify=True)
                drv.write(name, new, verify=True)
    return changes


# ====================================================================== R5 / C12
def reset_check(session, names=None):
    """registers whose value differs from the documented reset value"""
    names = names or [session.current()]
    out = {}
    for n in names:
        drv = session.block(n)
        regs = rw_registers(drv.rb)
        cur = drv.read(*[r.name for r in regs])
        out[n] = [(r.name, cur[r.name], r.readback(r.reset)) for r in regs
                  if r.readback(cur[r.name]) != r.readback(r.reset)]
    return out


def integrity_check(session, reference=None, names=None):
    """after a (re)connect: RW registers against a profile or the drivers' shadow
    (a floating uart_rxd while the adapter was out can change registers)"""
    names = names or [session.current()]
    out = {}
    for n in names:
        drv = session.block(n)
        if reference is not None:
            ref = reference["blocks"].get(n, {})
        else:
            ref = {k: v for k, (v, _t) in drv.shadow.items() if drv.rb.reg(k).access == "rw"}
        if not ref:
            out[n] = None                     # nothing known to compare with
            continue
        cur = drv.read(*ref)
        out[n] = [(k, cur[k], v) for k, v in ref.items()
                  if drv.rb.reg(k).readback(cur[k]) != drv.rb.reg(k).readback(v)]
    return out


# ====================================================================== C9
def decode_log(events, block=None, baud=921600):
    """RecordingTransport events -> text lines.  Tracks the selected block from the
    ID replies; replies are matched to the reads in order.  The time column is an
    estimate: line time of the bytes written plus the recorded sleeps."""
    lines = []
    blk = regmap.BLOCKS[block] if block else None
    pending = []                               # addresses of reads waiting for replies
    dump_left = 0
    t = 0.0
    bt = 10.0 / baud

    def name(addr):
        if blk is None:
            return "%02Xh" % addr
        r, k = blk.at(addr)
        if r is None:
            return "%s.%02Xh (unmapped)" % (blk.name, addr)
        return "%s.%s%s" % (blk.name, r.name, "[%d]" % k if r.nbytes > 1 else "")

    for ev in events:
        kind = ev[0]
        ts = "%10.4f ms" % (t * 1e3)
        if kind == "w":
            data = bytes.fromhex(ev[1])
            t += len(data) * bt
            i = 0
            while i < len(data):
                c = data[i]
                if c == 0x57 and i + 2 < len(data):
                    lines.append("%s  W %s = %02Xh" % (ts, name(data[i + 1]), data[i + 2]))
                    i += 3
                elif c == 0x52 and i + 1 < len(data):
                    pending.append(data[i + 1])
                    i += 2
                elif c == 0x44 and i + 4 < len(data):
                    off = data[i + 1] | data[i + 2] << 8
                    n = data[i + 3] | data[i + 4] << 8
                    lines.append("%s  D off %d, %d words" % (ts, off, n))
                    dump_left += 4 * n
                    i += 5
                elif c == 0x53 and data[i + 1:i + 2] == b"\xA5" and i + 2 < len(data):
                    k = data[i + 2] - regmap.PROTOCOL["select_base"]
                    tgt = [b.name for b in regmap.BLOCKS.values() if b.sw == k]
                    lines.append("%s  S select %s" % (ts, tgt[0] if tgt else "SW1:SW0"))
                    i += 3
                else:
                    lines.append("%s  ? %02Xh" % (ts, c))
                    i += 1
        elif kind == "r":
            data = bytes.fromhex(ev[2])
            t += len(data) * bt
            if dump_left and data:
                k = min(dump_left, len(data))
                dump_left -= k
                lines.append("%s  dump data %d bytes" % (ts, k))
                data = data[k:]
            for b in data:
                if not pending:
                    lines.append("%s  unexpected byte %02Xh" % (ts, b))
                    continue
                a = pending.pop(0)
                if a == 0 and regmap.block_by_id(b) is not None:
                    blk = regmap.block_by_id(b)
                lines.append("%s  R %s -> %02Xh" % (ts, name(a), b))
            if len(ev) > 1 and ev[1] > len(bytes.fromhex(ev[2])) and not dump_left:
                lines.append("%s  (timeout: %d of %d bytes)" % (ts, len(bytes.fromhex(ev[2])), ev[1]))
        elif kind == "f":
            if pending:
                lines.append("%s  purge (%d replies lost)" % (ts, len(pending)))
            else:
                lines.append("%s  purge" % ts)
            pending = []
            dump_left = 0
        elif kind == "s":
            t += float(ev[1])
    return lines

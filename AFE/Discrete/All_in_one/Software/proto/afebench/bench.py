"""afebench.bench - two boards on one cable (SOFTWARE_PLAN.md 1.3, C11, 4.4)

    bench = Bench(Session(link_a, op, serial="AIO-001"), Session(link_b, op, serial="AIO-002"),
                  cable=dict(name="USB-C 1 m", length_m=1.0))
    bench["A"].block("TX").start(...)     # the interlock idles B's TX first, if it may be driving

Roles: each connection is board "A" or "B".  Session.role is set here and every
result carries it (Result.board = "<serial> (A)").

TX interlock (SR14): both TX drivers sit on the same D+ / D-.  Every start of a TX
that will drive the line (DRV_DIS = 0) first idles the other board's TX
(GO = 0, RPT = 0, DRV_DIS = 1), through a guided switch to its TX block when
needed.  Whether the other TX may be driving is taken from its driver shadow
(one driver per block, so the shadow is what this program last wrote): unknown,
or GO = 1 with DRV_DIS = 0 counts as driving; a single shot (RPT = 0) only within
SINGLE_S of its start.  Bench.all_idle() is the abort path.

Port roles (C11): the CH340 has no USB serial number, so a role is remembered by
the adapter's USB location path (BoardMap, boards.json); a changed location or COM
name gives a warning.  identify() lets the TX LED blink with the drivers clamped,
so the line stays idle, and asks which board blinks.
"""
import json
import os

from . import regmap

SINGLE_S = 0.01            # a single-shot TX (chirp, one packet) is over after this


class InterlockError(Exception):
    pass


class Bench:
    ROLES = ("A", "B")

    def __init__(self, a, b, cable=None):
        self.s = {"A": a, "B": b}
        self.cable = dict(name="", length_m=None, loss_db=None)
        self.cable.update(cable or {})
        self.events = []                    # (t, role starting, action)
        for role, s in self.s.items():
            s.role = role
            s.bench = self
            s.board_label = "%s (%s)" % (s.serial, role)
            s.driver("TX").before_start = (lambda drv, r=role: self.interlock(r))

    def __getitem__(self, role):
        return self.s[role]

    def other(self, role):
        return "B" if role == "A" else "A"

    # ---------------------------------------------------------------- interlock
    def tx_may_drive(self, role):
        drv = self.s[role].driver("TX")
        if "CTRL" not in drv.shadow:
            return True                     # unknown: an earlier program may have left it running
        v, t = drv.shadow["CTRL"]
        ctrl = drv.rb.reg("CTRL")
        go, rpt, dis = (ctrl.field(f).get(v) for f in ("GO", "RPT", "DRV_DIS"))
        if not go or dis:
            return False
        if not rpt and self.s[role].clock.now() - t > SINGLE_S:
            return False
        return True

    def interlock(self, role):
        """called by TxDriver.start of `role` before it drives the line"""
        o = self.other(role)
        if self.tx_may_drive(o):
            self.s[o].block("TX").idle()
            self.events.append((self.s[role].clock.now(), role, "idled TX of %s" % o))
        if self.tx_may_drive(o):
            raise InterlockError("the TX of board %s could not be idled" % o)

    def all_idle(self):
        """abort path: every TX idle (guided switches where needed)"""
        for role in self.ROLES:
            if self.tx_may_drive(role):
                self.s[role].block("TX").idle()

    # ---------------------------------------------------------------- C11
    def identify(self, role, seconds=3.0):
        """TX LED of `role` blinks (Test_Packet with repeat, DRV_DIS = 1: the line stays
        idle); the operator confirms which board blinks.  Returns True if confirmed."""
        s = self.s[role]
        tx = s.block("TX")
        tx.set(CTRL={"DRV_DIS": 1})
        tx.start("TEST_PACKET", "HS", rpt=True, gap=0xFFFF)
        ok = s.op.confirm("Board %s: does the TX LED (LD1) blink on the board you labelled %s?" % (s.serial, role))
        s.clock.sleep(min(seconds, 0.01))
        tx.idle()
        return ok


# ====================================================================== C11 port map
class BoardMap:
    """boards.json: role -> {location, port, serial}; checked against the ports present"""

    def __init__(self, path):
        self.path = path
        self.roles = {}
        if path and os.path.exists(path):
            with open(path) as f:
                self.roles = json.load(f).get("roles", {})

    def assign(self, role, port, location=None, serial=None):
        if role not in Bench.ROLES:
            raise ValueError("role A or B")
        self.roles[role] = dict(port=port, location=location, serial=serial)
        if self.path:
            os.makedirs(os.path.dirname(os.path.abspath(self.path)), exist_ok=True)
            with open(self.path, "w") as f:
                json.dump({"roles": self.roles}, f, indent=1)

    def resolve(self, ports):
        """ports: general.list_ports() -> ({role: port device}, [warnings]).  The location
        path decides; a port name alone is used (with a warning) when the location is unknown."""
        out, warn = {}, []
        by_loc = {p["location"]: p for p in ports if p.get("location")}
        by_dev = {p["device"]: p for p in ports}
        for role, d in sorted(self.roles.items()):
            p = by_loc.get(d.get("location")) if d.get("location") else None
            if p is not None:
                if p["device"] != d.get("port"):
                    warn.append("board %s: the adapter at USB location %s is now %s (was %s)"
                                % (role, d["location"], p["device"], d.get("port")))
                out[role] = p["device"]
            elif d.get("port") in by_dev:
                p = by_dev[d["port"]]
                if d.get("location"):
                    warn.append("board %s: %s is at USB location %s, not %s: adapter moved? identify the board"
                                % (role, d["port"], p.get("location"), d["location"]))
                out[role] = d["port"]
            else:
                warn.append("board %s: no adapter at USB location %s / %s" % (role, d.get("location"), d.get("port")))
        if len(set(out.values())) < len(out):
            warn.append("both roles map to the same port")
        return out, warn


def emulated(cable=None, params_a=None, params_b=None, outdir=None, caldir="", answer_manual=True):
    """two emulated boards on one cable, sharing a virtual clock -> (Bench, board_a, board_b)"""
    from .emulator import AioBoard, BoardParams, Cable, connect
    from .protocol import Link
    from .session import EmulatorOperator, Session
    from .transport import EmulatorTransport, VirtualClock
    pa = params_a or BoardParams(seed=1, clk_ppm=12.0)
    pb = params_b or BoardParams(seed=2, clk_ppm=-25.0)
    a, b = AioBoard(name="A", params=pa), AioBoard(name="B", params=pb)
    cab = cable if isinstance(cable, Cable) else Cable(**(cable or {}))
    connect(a, b, cab)
    clock = VirtualClock()
    op = EmulatorOperator({"A": a, "B": b}, answer_manual=answer_manual)
    sa = Session(Link(EmulatorTransport(a, clock=clock)), op, serial="EMU-A", outdir=outdir, caldir=caldir)
    sb = Session(Link(EmulatorTransport(b, clock=clock)), op, serial="EMU-B", outdir=outdir, caldir=caldir)
    bench = Bench(sa, sb, cable=dict(name=cab.name, length_m=cab.length_m, loss_db=None))
    return bench, a, b


def block_sw(name):
    b = regmap.BLOCKS[name]
    return "%d%d" % (b.sw >> 1, b.sw & 1)

"""afebench.session - one board on one link, with an operator (C4, C5, Q1, Q4)

    s = Session(link, ConsoleOperator(), serial="AIO-001", outdir="results")
    rx = s.block("RX")          # guided switch (C4) if the switches select another block
    s.cal.set("rx.sq_ratio", 0.094, "X9")

Session.block(name) returns the same driver object every time, so the shadow of a
deselected block survives (C5).  The operator is the person at the bench:
  ConsoleOperator   prompts on the terminal (switch positions, [M] readings)
  EmulatorOperator  flips the emulated switches and answers [M] readings from the
                    emulator's ground truth (or skips them), so every function and
                    procedure also runs unattended against the emulator
  ScriptOperator    answers from a dict / list (tests, scripted runs)
Two boards: bench.Bench sets role, board label and the TX interlock.
"""
import os
import sys

from . import blocks, limits, regmap
from .protocol import BlockMismatch, LinkError
from .results import Calibration


class Cancelled(Exception):
    pass


# ====================================================================== operators
class Operator:
    interactive = False

    def ask_switch(self, session, block):
        """make SW1:SW0 select `block` (show the instruction / flip the switches)"""
        raise NotImplementedError

    def measure(self, key, prompt, unit, role=None):
        """an [M] reading on board `role`; None = skipped"""
        return None

    def confirm(self, text):
        """an [M] action ("connect 26 MHz to J3"); False = skip the step"""
        return True

    def info(self, text):
        pass


class ConsoleOperator(Operator):
    interactive = True

    def __init__(self, out=sys.stderr, inp=input):
        self.out, self.inp = out, inp

    def ask_switch(self, session, block):
        b = regmap.BLOCKS[block]
        self.out.write("\n>>> Set SW1:SW0 = %d%d (%s block) on board %s, then wait ...\n"
                       % (b.sw >> 1, b.sw & 1, block, session.board_label))
        self.out.flush()

    def measure(self, key, prompt, unit, role=None):
        where = "board %s: " % role if role else ""
        while True:
            a = self.inp("[M] %s%s [%s] (Enter = skip, q = cancel): " % (where, prompt, unit)).strip()
            if not a:
                return None
            if a.lower() == "q":
                raise Cancelled(prompt)
            try:
                return float(a)
            except ValueError:
                self.out.write("    a number, please\n")

    def confirm(self, text):
        a = self.inp("[M] %s  (Enter = done, s = skip, q = cancel): " % text).strip().lower()
        if a == "q":
            raise Cancelled(text)
        return a != "s"

    def info(self, text):
        self.out.write(text + "\n")


class EmulatorOperator(Operator):
    """drives AioBoard instances: switches flipped instantly, readings from `truth`"""

    def __init__(self, boards, truth=None, answer_manual=True, hooks=None):
        from .emulator.truth import CONFIRM_HOOKS, default_truth
        self.boards = boards if isinstance(boards, dict) else {"A": boards}
        first = next(iter(self.boards.values()))
        self.truth = default_truth(first)
        for role, b in self.boards.items():                     # per board: "<key>@A"
            self.truth.update({"%s@%s" % (k, role): v for k, v in default_truth(b).items()})
        self.truth.update(truth or {})
        self.answer_manual = answer_manual
        self.hooks = CONFIRM_HOOKS if hooks is None else hooks
        self.log = []

    def board_of(self, session):
        return self.boards.get(session.role) or next(iter(self.boards.values()))

    def ask_switch(self, session, block):
        b = self.board_of(session)
        b.set_switches(regmap.BLOCKS[block].sw)
        self.log.append(("switch", session.role, block))

    def measure(self, key, prompt, unit, role=None):
        self.log.append(("measure", key, prompt))
        if not self.answer_manual:
            return None
        f = self.truth.get("%s@%s" % (key, role), self.truth.get(key))
        return f() if callable(f) else f

    def confirm(self, text):
        self.log.append(("confirm", text))
        for prefix, fn in self.hooks:
            if text.startswith(prefix):
                for b in self.boards.values():
                    fn(b)
        return True

    def info(self, text):
        self.log.append(("info", text))


class ScriptOperator(Operator):
    """answers from a dict {key: value}; switches through a callback (or not at all)"""

    def __init__(self, answers=None, on_switch=None, confirm=True):
        self.answers = dict(answers or {})
        self.on_switch = on_switch
        self._confirm = confirm
        self.log = []

    def ask_switch(self, session, block):
        self.log.append(("switch", block))
        if self.on_switch:
            self.on_switch(block)

    def measure(self, key, prompt, unit, role=None):
        self.log.append(("measure", key))
        return self.answers.get("%s@%s" % (key, role), self.answers.get(key))

    def confirm(self, text):
        self.log.append(("confirm", text))
        return self._confirm

    def info(self, text):
        self.log.append(("info", text))


class RecordingOperator(Operator):
    """wraps an operator and records its answers as transcript "o" events
    (RecordingTransport.note), so a replay can answer the same (ReplayOperator)"""

    def __init__(self, inner, rec):
        self.inner, self.rec = inner, rec
        self.interactive = inner.interactive

    def ask_switch(self, session, block):
        self.inner.ask_switch(session, block)
        self.rec.note("switch", block)

    def measure(self, key, prompt, unit, role=None):
        v = self.inner.measure(key, prompt, unit, role)
        self.rec.note("measure", [key, v])
        return v

    def confirm(self, text):
        ok = self.inner.confirm(text)
        self.rec.note("confirm", [text, bool(ok)])
        return ok

    def info(self, text):
        self.inner.info(text)


class ReplayOperator(Operator):
    """answers from the "o" events of a transcript (ReplayTransport.answers)"""

    def __init__(self, answers):
        self.answers = list(answers)
        self.pos = 0

    def _next(self, kind, what):
        from .transport import ReplayMismatch
        if self.pos >= len(self.answers):
            raise ReplayMismatch("operator answers ended, %s %s expected" % (kind, what))
        e = self.answers[self.pos]
        if e[1] != kind:
            raise ReplayMismatch("operator answer %d: %s, now %s %s" % (self.pos, e, kind, what))
        self.pos += 1
        return e[2]

    def ask_switch(self, session, block):
        from .transport import ReplayMismatch
        if self._next("switch", block) != block:
            raise ReplayMismatch("switch to %s, recorded otherwise" % block)

    def measure(self, key, prompt, unit, role=None):
        from .transport import ReplayMismatch
        k, v = self._next("measure", key)
        if k != key:
            raise ReplayMismatch("reading %s, recorded %s" % (key, k))
        return v

    def confirm(self, text):
        from .transport import ReplayMismatch
        t, ok = self._next("confirm", text)
        if t != text:
            raise ReplayMismatch("confirm %r, recorded %r" % (text, t))
        return ok

    @property
    def done(self):
        return self.pos == len(self.answers)


# ====================================================================== session
class Session:
    def __init__(self, link, operator=None, serial="A", role="A", outdir="results", caldir=None,
                 lim=None, switch_timeout=120.0):
        self.link = link
        self.op = operator or ConsoleOperator()
        self.serial = serial
        self.role = role
        self.outdir = outdir
        self.limits = lim or limits.load()
        caldir = caldir if caldir is not None else os.path.join(outdir, "calib")
        self.cal = Calibration.for_board(caldir, serial) if caldir else Calibration(None, serial)
        self.drivers = {}
        self.switch_timeout = switch_timeout
        self.results = []
        self.bench = None
        self.board_label = serial

    @property
    def clock(self):
        return self.link.clock

    def driver(self, name):
        if name not in self.drivers:
            calib = {"sq_ratio": self.cal.get("rx.sq_ratio"), "dc_ratio": self.cal.get("rx.dc_ratio")}
            self.drivers[name] = blocks.DRIVERS[name](self.link, {k: v for k, v in calib.items() if v})
        return self.drivers[name]

    def current(self):
        """name of the block the switches select (resync on a link error)"""
        return self.link.identify().name

    def block(self, name):
        """driver of `name`; selects the block over the UART (FW-1), with an older
        bitstream after a guided switch (C4)"""
        name = name.upper()
        try:
            if self.link.read_id() == regmap.BLOCKS[name].id:
                return self.driver(name)
        except LinkError:
            pass
        want = regmap.BLOCKS[name]
        if self.link.select(want):
            return self.driver(name)
        self.op.ask_switch(self, name)
        t_end = self.clock.now() + self.switch_timeout
        while self.clock.now() < t_end:
            try:
                if self.link.read_id() == want.id:
                    return self.driver(name)
            except LinkError:
                try:
                    self.link.resync()
                except LinkError:
                    pass
            self.clock.sleep(0.05)
        raise BlockMismatch(want, self.link.read_id())

    def measure(self, key, prompt, unit):
        """an [M] reading on this board (the operator knows the role)"""
        return self.op.measure(key, prompt, unit, role=self.role if self.bench else None)

    def new_result(self, func, title, block=None, **kw):
        from .results import Result
        r = Result(func, title, block=block, board=self.board_label, limits=self.limits, **kw)
        self.results.append(r)
        return r

    def finish(self, result, save=True):
        """saves the result into outdir; returns the JSON path (None without outdir)"""
        if save and self.outdir:
            return result.save(self.outdir)
        return None

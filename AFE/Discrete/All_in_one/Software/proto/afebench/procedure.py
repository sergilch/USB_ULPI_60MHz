"""afebench.procedure - step-list procedures (Q1; T9, X11, P10, D11, X-5)

Step lists are data: Software/shared/procedures/*.yaml (schema below), shared with
the C++ application.  A step can do any of, in this order:

  confirm:  "text"                       [M] action by the operator (skip = step skipped)
  set:      {block: TX, regs: {TERM: {HS_TERM_EN: 1}, GAP: 256}}   setup writes
  action:   name                         registered function (ACTIONS) with
  args:     {...}                        keyword arguments; its Result's verdicts count
  expect:   {block: RX, reg: STATUS, fields: {MMCM_LOCKED: 1}}     [A] field check
  measure:  [{key: limit.id, prompt: "...", unit: mV}, ...]        [M] readings judged
                                                                   against the limits
Procedure file:
  id, title, src (board-doc section), block (optional), include: [other ids] (wizard),
  steps: [{id, title, kind: auto|manual, text, ...}]

    run = Runner(session).run("pll_bringup")          # -> Run (JSON in session.outdir)
    run = Runner(session).run("pll_bringup", resume="runs/pll_bringup_A_....json")
"""
import datetime
import json
import os
import re

from . import cross, general, sweeps
from .limits import FAIL, INFO, MARGINAL, PASS
from .results import ORDER, _jsonable

HERE = os.path.dirname(os.path.abspath(__file__))
PROC_DIR = os.path.normpath(os.path.join(HERE, "..", "..", "shared", "procedures"))

STEP_KEYS = {"id", "title", "kind", "text", "confirm", "set", "action", "args", "expect", "measure", "optional"}
PROC_KEYS = {"id", "title", "src", "block", "include", "steps", "desc"}
SKIPPED = "skipped"
ID_RE = re.compile(r"^[a-z][a-z0-9_]*$")


class ProcedureError(ValueError):
    pass


# ====================================================================== built-in actions
def _expect_fields(s, block, reg, fields):
    drv = s.block(block)
    v = drv.decode(reg)
    bad = {k: (v.get(k), want) for k, want in fields.items() if str(v.get(k)) != str(want)}
    r = s.new_result("expect", "%s.%s fields" % (block, reg), block=block, settings=dict(fields=fields))
    r.derive("read", v)
    r.verdicts.append(dict(key="%s.%s" % (block.lower(), reg.lower()), label="%s.%s %s" % (block, reg, fields),
                           value=v, unit="", verdict=FAIL if bad else PASS, window=str(fields), src="step"))
    if bad:
        r.note("differs: %s" % bad)
    return r


def _rx_en_off(s, dwell=0.05):
    """X11 step 8: RX_EN = 0 -> SQUELCH_A = 1, DISC_A = 0, counters stop"""
    rx = s.block("RX")
    r = s.new_result("X11.8", "RX_EN off", block="RX")
    rx.set(CTRL={"RX_EN": 0})
    c0 = rx.counters()
    s.clock.sleep(dwell)
    c1 = rx.counters()
    st = rx.status()
    ok = c0 == c1 and st["SQUELCH_A"] == 1 and st["DISC_A"] == 0
    r.derive("counts", dict(sq=rx.delta16(c1[0], c0[0]), dc=rx.delta16(c1[1], c0[1])))
    r.derive("status", st)
    r.verdicts.append(dict(key="rx.en_off", label="counters stopped, SQUELCH_A = 1, DISC_A = 0", value=int(ok),
                           unit="", verdict=PASS if ok else FAIL, window="1", src="rx_board.md 10.8"))
    rx.set(CTRL={"RX_EN": 1})
    return r


def _tx_line_check(s):
    """T9 step 8 (last item): STATUS RXDP / RXDM follow the line with FS_RX_EN = 1:
    both low without pull-up (SE0), DP high with DP_PULLUP_EN (raw levels: J or K
    depends on the speed setting)"""
    tx = s.block("TX")
    r = s.new_result("T9.8", "TX line receivers", block="TX", columns=["dp_pullup", "rxdp", "rxdm"])
    term0 = tx.get("TERM")
    tx.stop()
    ok = True
    for pu, want in ((0, (0, 0)), (1, (1, 0))):
        tx.set(TERM={"FS_RX_EN": 1, "DP_PULLUP_EN": pu, "HS_TERM_EN": 0})
        s.clock.sleep(0.001)
        st = tx.status()
        r.add(pu, st["RXDP"], st["RXDM"])
        ok &= (st["RXDP"], st["RXDM"]) == want
    tx.write("TERM", term0)
    r.verdicts.append(dict(key="tx.line_state", label="SE0 / J follow the pull-up", value=int(ok), unit="",
                           verdict=PASS if ok else FAIL, window="DP/DM 0/0, 1/0", src="tx_board.md 10.8"))
    return r


ACTIONS = {
    "expect_fields": _expect_fields,
    "rx_en_off": _rx_en_off,
    "tx_line_check": _tx_line_check,
    "tx_preset": sweeps.tx_preset,
    "tx_dac": sweeps.tx_dac,
    "tx_amp_steps": sweeps.tx_amp_steps,
    "rx_counter_rates": sweeps.rx_counter_rates,
    "squelch_sweep": sweeps.squelch_sweep,
    "disc_sweep": sweeps.disc_sweep,
    "rx_capture_decode": sweeps.rx_capture_decode,
    "rx_tap_sweep": sweeps.rx_tap_sweep,
    "pll_vco_curve": sweeps.pll_vco_curve,
    "pll_lock_stats": sweeps.pll_lock_stats,
    "pll_reference_cases": sweeps.pll_reference_cases,
    "pll_phase_stats": sweeps.pll_phase_stats,
    "pll_stability": sweeps.pll_stability,
    "cdr_freq_cal": sweeps.cdr_freq_cal,
    "cdr_tuning_curve": sweeps.cdr_tuning_curve,
    "cdr_packet_test": sweeps.cdr_packet_test,
    "cdr_ber": sweeps.cdr_ber,
    "cdr_bathtub": sweeps.cdr_bathtub,
    "loopback": cross.loopback,
    "squelch_matrix": cross.squelch_matrix,
    "tx_rx_cdr": cross.tx_rx_cdr,
    "pll_cdr": cross.pll_cdr,
    "reset_check": lambda s, names=None: _reset_result(s, names),
}


def _reset_result(s, names):
    r = s.new_result("R5", "reset values")
    d = general.reset_check(s, names)
    r.derive("differences", {k: v for k, v in d.items()})
    n = sum(len(v) for v in d.values())
    r.verdicts.append(dict(key="regs.reset", label="RW registers at their reset values", value=n, unit="count",
                           verdict=PASS if n == 0 else FAIL, window="0", src="register map"))
    return r


# ====================================================================== loading
def proc_path(pid):
    return os.path.join(PROC_DIR, pid + ".yaml")


def available():
    if not os.path.isdir(PROC_DIR):
        return []
    return sorted(f[:-5] for f in os.listdir(PROC_DIR) if f.endswith(".yaml"))


def load(pid, lim=None, _seen=None):
    """procedure dict with includes expanded (steps get ids 'proc/step') and validated"""
    import yaml
    _seen = set(_seen or ())
    if pid in _seen:
        raise ProcedureError("include loop at %s" % pid)
    _seen.add(pid)
    path = proc_path(pid) if not os.path.exists(pid) else pid
    with open(path) as f:
        p = yaml.safe_load(f)
    where = os.path.basename(path)
    if not isinstance(p, dict):
        raise ProcedureError("%s: not a mapping" % where)
    unknown = set(p) - PROC_KEYS
    if unknown:
        raise ProcedureError("%s: unknown keys %s" % (where, sorted(unknown)))
    steps = []
    for inc in p.get("include") or []:
        sub = load(inc, lim, _seen)
        for st in sub["steps"]:
            st = dict(st)
            st["id"] = st["id"] if "/" in st["id"] else "%s/%s" % (sub["id"], st["id"])
            steps.append(st)
    ids = set(x["id"] for x in steps)
    for st in p.get("steps") or []:
        if not isinstance(st, dict) or "id" not in st:
            raise ProcedureError("%s: a step without id" % where)
        if not isinstance(st["id"], str) or not ID_RE.match(st["id"]):
            raise ProcedureError("%s: step id %r must be lower-case [a-z0-9_] text "
                                 "(YAML reads off / on / no / yes as booleans)" % (where, st["id"]))
        bad = set(st) - STEP_KEYS
        if bad:
            raise ProcedureError("%s step %s: unknown keys %s" % (where, st["id"], sorted(bad)))
        if st["id"] in ids:
            raise ProcedureError("%s: duplicate step id %s" % (where, st["id"]))
        ids.add(st["id"])
        if st.get("kind", "auto") not in ("auto", "manual"):
            raise ProcedureError("%s step %s: kind auto | manual" % (where, st["id"]))
        if "action" in st and st["action"] not in ACTIONS:
            raise ProcedureError("%s step %s: unknown action %s" % (where, st["id"], st["action"]))
        for m in st.get("measure") or []:
            if set(m) - {"key", "prompt", "unit", "label"}:
                raise ProcedureError("%s step %s: measure keys key / prompt / unit / label" % (where, st["id"]))
            if lim is not None and m["key"] not in lim:
                raise ProcedureError("%s step %s: no limit %s" % (where, st["id"], m["key"]))
        steps.append(st)
    return dict(id=p["id"], title=p["title"], src=p.get("src", ""), steps=steps)


# ====================================================================== running
class Run:
    def __init__(self, proc, session):
        self.proc = proc
        self.board = session.serial
        self.t_start = datetime.datetime.now().astimezone().isoformat(timespec="seconds")
        self.steps = {}                         # id -> dict(status, verdicts, results, values, note)
        self.path = None

    @property
    def verdict(self):
        vs = [st["status"] for st in self.steps.values() if st["status"] in ORDER]
        return max(vs, key=lambda x: ORDER[x]) if vs else INFO

    def to_dict(self):
        return _jsonable(dict(kind="afe_run", procedure=self.proc["id"], title=self.proc["title"], src=self.proc["src"],
                              board=self.board, t_start=self.t_start,
                              t_end=datetime.datetime.now().astimezone().isoformat(timespec="seconds"),
                              verdict=self.verdict, steps=self.steps,
                              order=[st["id"] for st in self.proc["steps"]]))

    def save(self, outdir):
        os.makedirs(outdir, exist_ok=True)
        if not self.path:
            ts = datetime.datetime.now().strftime("%Y%m%d_%H%M%S")
            self.path = os.path.join(outdir, "%s_%s_%s.json" % (self.proc["id"], self.board, ts))
        with open(self.path, "w") as f:
            json.dump(self.to_dict(), f, indent=1)
        return self.path

    def summary(self):
        lines = ["%s [%s]: %s" % (self.proc["title"], self.board, self.verdict)]
        for st in self.proc["steps"]:
            e = self.steps.get(st["id"])
            if e is None:
                lines.append("  %-8s %s" % ("-", st["id"]))
                continue
            lines.append("  %-8s %s  %s" % (e["status"], st["id"], st.get("title", "")))
            for v in e["verdicts"]:
                if v["verdict"] in (FAIL, MARGINAL):
                    lines.append("           %s %s = %s %s (%s)" % (v["verdict"], v["key"], v["value"], v["unit"], v["window"]))
            if e.get("note"):
                lines.append("           note: %s" % e["note"])
        return "\n".join(lines)


class Runner:
    def __init__(self, session, save_results=True):
        self.s = session
        self.save_results = save_results

    def run(self, pid, resume=None, only=None, stop_on_fail=False, progress=None):
        """runs every step (or only=[ids]); with resume=<run json>, steps already passed
        or judged there are kept and not repeated"""
        proc = load(pid, self.s.limits)
        run = Run(proc, self.s)
        if resume:
            with open(resume) as f:
                old = json.load(f)
            if old.get("procedure") != proc["id"]:
                raise ProcedureError("%s is a run of %s" % (resume, old.get("procedure")))
            run.steps = {k: v for k, v in old["steps"].items() if v["status"] in (PASS, INFO, MARGINAL)}
            run.path = resume
        for st in proc["steps"]:
            if only and st["id"] not in only:
                continue
            if st["id"] in run.steps:
                continue
            if progress:
                progress(st)
            e = self.step(st)
            run.steps[st["id"]] = e
            if self.s.outdir:
                run.save(os.path.join(self.s.outdir, "runs"))
            if stop_on_fail and e["status"] == FAIL:
                break
        if self.s.outdir:
            run.save(os.path.join(self.s.outdir, "runs"))
        return run

    def step(self, st):
        s = self.s
        e = dict(status=INFO, verdicts=[], results=[], values={}, note="")
        if st.get("text"):
            s.op.info("[%s] %s" % (st["id"], st["text"].strip()))
        try:
            if st.get("confirm") and not s.op.confirm(st["confirm"]):
                e["status"] = SKIPPED
                e["note"] = "skipped by the operator"
                return e
            if st.get("set"):
                blk = s.block(st["set"]["block"])
                for reg, v in st["set"]["regs"].items():
                    if isinstance(v, dict):
                        blk.set(verify=True, **{reg: v})
                    else:
                        blk.write(reg, int(v), verify=blk.rb.reg(reg).access == "rw")
            if st.get("action"):
                args = dict(st.get("args") or {})
                res = ACTIONS[st["action"]](s, **args)
                if res is not None:
                    if self.save_results and s.outdir:
                        res.save(s.outdir)
                    e["results"].append(res.to_dict() if len(res.rows) < 400 else
                                        dict(func=res.func, title=res.title, verdict=res.verdict,
                                             derived=_jsonable(res.derived), verdicts=res.verdicts, notes=res.notes))
                    e["verdicts"] += res.verdicts
                    if res.notes:
                        e["note"] = "; ".join(res.notes)
            if st.get("expect"):
                res = _expect_fields(s, **st["expect"])
                e["verdicts"] += res.verdicts
            for m in st.get("measure") or []:
                lim = s.limits[m["key"]]
                v = s.measure(m["key"], m.get("prompt", lim.desc), m.get("unit", lim.unit))
                e["values"][m.get("label") or m["key"]] = v
                e["verdicts"].append(dict(key=m["key"], label=m.get("label") or lim.desc, value=v, unit=lim.unit,
                                          verdict=SKIPPED if v is None else lim.verdict(v), window=lim.window(),
                                          src=lim.src))
        except Exception as ex:                    # a step error is a failed step, the run goes on
            from .session import Cancelled
            if isinstance(ex, Cancelled):
                raise
            e["status"] = FAIL
            e["note"] = "error: %s: %s" % (type(ex).__name__, ex)
            return e
        vs = [v["verdict"] for v in e["verdicts"]]
        judged = [v for v in vs if v in ORDER and v != INFO]
        if judged:
            e["status"] = max(judged, key=lambda x: ORDER[x])
        elif vs and all(v == SKIPPED for v in vs):
            e["status"] = SKIPPED
        else:
            e["status"] = INFO
        return e

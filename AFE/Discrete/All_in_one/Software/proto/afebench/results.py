"""afebench.results - Result objects (Q3) and the calibration database (Q4)

    r = Result("P5", "VCO tuning curve", block="PLL", columns=["v_dac", "v_tune", "f_hz"])
    r.add(3.2, 3.19, 480.1e6)
    r.derive("v480_V", 3.19)
    r.judge("pll.vco.v480", 3.19)                     # verdict from aio_limits.yaml
    r.save(outdir)                                     # P5_<time>.json + .csv

The CSV keeps the column format of the Python host scripts where one existed
(pll_host.py sweep: v_dac,v_tune,f_hz; cdr_host.py sweep: va_mV,f_Hz,cdr_ch_out_V).
"""
import csv
import datetime
import json
import os
import re

from . import limits as limits_mod

ORDER = {limits_mod.FAIL: 3, limits_mod.MARGINAL: 2, limits_mod.PASS: 1, limits_mod.INFO: 0}


def _now():
    return datetime.datetime.now().astimezone().isoformat(timespec="seconds")


def _jsonable(x):
    if isinstance(x, dict):
        return {str(k): _jsonable(v) for k, v in x.items()}
    if isinstance(x, (list, tuple)):
        return [_jsonable(v) for v in x]
    if isinstance(x, (bytes, bytearray)):
        return x.hex()
    if isinstance(x, float) and (x != x or x in (float("inf"), float("-inf"))):
        return None
    return x


class Result:
    def __init__(self, func, title, block=None, board=None, settings=None, columns=None, limits=None):
        self.func, self.title, self.block, self.board = func, title, block, board
        self.settings = dict(settings or {})
        self.columns = list(columns or [])
        self.rows = []
        self.derived = {}
        self.verdicts = []                 # dicts: key, value, verdict, unit, window, src
        self.notes = []
        self.files = []
        self.t_start = _now()
        self.t_end = None
        self.limits = limits

    # ---- content ----
    def add(self, *values):
        if self.columns and len(values) != len(self.columns):
            raise ValueError("%s: %d values for %d columns" % (self.func, len(values), len(self.columns)))
        self.rows.append(list(values))

    def column(self, name):
        i = self.columns.index(name)
        return [r[i] for r in self.rows]

    def derive(self, key, value):
        self.derived[key] = value
        return value

    def note(self, text):
        self.notes.append(text)

    def judge(self, key, value, label=None):
        """verdict of value against limit `key`; None (not measured) -> skipped"""
        lim = (self.limits or limits_mod.load()).get(key)
        if lim is None:
            raise KeyError("no limit %r in aio_limits.yaml" % key)
        v = "skipped" if value is None else lim.verdict(value)
        self.verdicts.append(dict(key=key, label=label or lim.desc, value=value, unit=lim.unit,
                                  verdict=v, window=lim.window(), src=lim.src))
        return v

    @property
    def verdict(self):
        """worst verdict: FAIL > MARGINAL > PASS > INFO; no judged limits -> INFO"""
        vs = [v["verdict"] for v in self.verdicts if v["verdict"] in ORDER]
        return max(vs, key=lambda x: ORDER[x]) if vs else limits_mod.INFO

    @property
    def passed(self):
        return self.verdict != limits_mod.FAIL

    # ---- output ----
    def to_dict(self):
        return _jsonable(dict(func=self.func, title=self.title, block=self.block, board=self.board,
                              t_start=self.t_start, t_end=self.t_end or _now(), settings=self.settings,
                              columns=self.columns, rows=self.rows, derived=self.derived,
                              verdicts=self.verdicts, verdict=self.verdict, notes=self.notes, files=self.files))

    def save(self, outdir, stem=None):
        """writes <stem>.json and, with a table, <stem>.csv; returns the json path"""
        self.t_end = self.t_end or _now()
        os.makedirs(outdir, exist_ok=True)
        if stem is None:
            ts = datetime.datetime.now().strftime("%Y%m%d_%H%M%S_%f")[:-3]
            board = re.sub(r"[^A-Za-z0-9_.-]+", "_", self.board or "").strip("_")
            stem = "%s%s_%s" % (self.func, "_" + board if board else "", ts)
        base = os.path.join(outdir, stem)
        if self.columns and self.rows:
            with open(base + ".csv", "w", newline="") as f:
                w = csv.writer(f)
                w.writerow(self.columns)
                w.writerows(self.rows)
            self.files.append(os.path.basename(base + ".csv"))
        with open(base + ".json", "w") as f:
            json.dump(self.to_dict(), f, indent=1)
        return base + ".json"

    def summary(self):
        lines = ["%s %s%s: %s" % (self.func, self.title, " [%s]" % self.board if self.board else "", self.verdict)]
        for k, v in self.derived.items():
            if isinstance(v, (list, dict)) and len(str(v)) > 100:
                continue
            lines.append("  %s = %s" % (k, _fmt(v)))
        for v in self.verdicts:
            lines.append("  %-8s %s = %s %s  (%s)" % (v["verdict"], v["key"], _fmt(v["value"]), v["unit"], v["window"]))
        for n in self.notes:
            lines.append("  note: " + n)
        return "\n".join(lines)


def _fmt(v):
    if isinstance(v, float):
        return "%.6g" % v
    return str(v)


# ====================================================================== calibration DB (Q4)
class Calibration:
    """per-board JSON: {key: {"value": v, "t": iso, "src": func}} plus a history list.
    Keys used: rx.sq_ratio, rx.dc_ratio, rx.v_sq_code, rx.v_disc_code, rx.tap_s,
    cdr.va_480_mV, cdr.idly_centre, pll.v480_V, tx.amp_mV_per_code"""

    def __init__(self, path=None, board="A"):
        self.path = path
        self.board = board
        self.data = {}
        self.history = []
        if path and os.path.exists(path):
            with open(path) as f:
                d = json.load(f)
            self.data = d.get("values", {})
            self.history = d.get("history", [])
            self.board = d.get("board", board)

    @classmethod
    def for_board(cls, caldir, serial):
        return cls(os.path.join(caldir, "%s.json" % serial), serial)

    def get(self, key, default=None):
        e = self.data.get(key)
        return default if e is None else e["value"]

    def set(self, key, value, src=""):
        e = dict(value=value, t=_now(), src=src)
        self.data[key] = e
        self.history.append(dict(key=key, **e))
        self.save()

    def as_dict(self):
        return {k: e["value"] for k, e in self.data.items()}

    def save(self):
        if not self.path:
            return
        os.makedirs(os.path.dirname(os.path.abspath(self.path)), exist_ok=True)
        with open(self.path, "w") as f:
            json.dump(dict(board=self.board, values=self.data, history=self.history[-500:]), f, indent=1)

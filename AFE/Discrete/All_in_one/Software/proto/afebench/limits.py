"""afebench.limits - test limits (Software/shared/limits/*.yaml) and verdicts

    from afebench import limits
    lim = limits.load()                       # validated {id: Limit}
    lim["pll.vco.v480"].verdict(3.55)         # -> "marginal"

Verdicts: "pass", "marginal" (inside min..max, outside exp_min..exp_max),
"fail", "info" (kind: info, never judged).  Schema: header of aio_limits.yaml.
"""
import math
import os
import re

HERE = os.path.dirname(os.path.abspath(__file__))
DEFAULT_PATH = os.path.normpath(os.path.join(HERE, "..", "..", "shared", "limits", "aio_limits.yaml"))
ID_RE = re.compile(r"^[a-z][a-z0-9_]*(\.[a-z0-9_]+)+$")
KEYS = {"desc", "unit", "kind", "min", "max", "exp_min", "exp_max", "typ", "src"}

PASS, MARGINAL, FAIL, INFO = "pass", "marginal", "fail", "info"


class LimitError(Exception):
    pass


class Limit:
    def __init__(self, lid, d):
        where = "limit %s" % lid
        if not ID_RE.match(lid):
            raise LimitError("%s: id must be dotted lower case" % where)
        unknown = set(d) - KEYS
        if unknown:
            raise LimitError("%s: unknown keys %s (unquoted comma in a flow mapping?)" % (where, sorted(unknown)))
        for k in ("desc", "unit", "kind", "src"):
            if not d.get(k):
                raise LimitError("%s: '%s' missing" % (where, k))
        self.id = lid
        self.desc, self.unit, self.kind, self.src = str(d["desc"]), str(d["unit"]), d["kind"], str(d["src"])
        if self.kind not in ("limit", "info"):
            raise LimitError("%s: kind must be limit or info" % where)
        num = {}
        for k in ("min", "max", "exp_min", "exp_max", "typ"):
            v = d.get(k)
            if v is not None:
                if isinstance(v, bool) or not isinstance(v, (int, float)):
                    raise LimitError("%s: %s must be a number" % (where, k))
                num[k] = float(v)
        self.min, self.max = num.get("min"), num.get("max")
        self.exp_min, self.exp_max, self.typ = num.get("exp_min"), num.get("exp_max"), num.get("typ")
        if self.kind == "limit" and self.min is None and self.max is None:
            raise LimitError("%s: a limit needs min and / or max" % where)
        if self.kind == "info" and (self.min is not None or self.max is not None
                                    or self.exp_min is not None or self.exp_max is not None):
            raise LimitError("%s: info entries carry typ only" % where)
        lo = -math.inf if self.min is None else self.min
        hi = math.inf if self.max is None else self.max
        if lo > hi:
            raise LimitError("%s: min > max" % where)
        elo = lo if self.exp_min is None else self.exp_min
        ehi = hi if self.exp_max is None else self.exp_max
        if not lo <= elo <= ehi <= hi:
            raise LimitError("%s: expected window must lie inside min..max" % where)

    def verdict(self, value):
        if self.kind == "info":
            return INFO
        if value is None or (isinstance(value, float) and math.isnan(value)):
            return FAIL
        if (self.min is not None and value < self.min) or (self.max is not None and value > self.max):
            return FAIL
        if (self.exp_min is not None and value < self.exp_min) or (self.exp_max is not None and value > self.exp_max):
            return MARGINAL
        return PASS

    def window(self):
        """text such as '2.6 .. 3.5 V' for reports"""
        def f(x):
            return "%g" % x
        if self.kind == "info":
            return "typ %s %s" % (f(self.typ), self.unit) if self.typ is not None else "-"
        if self.min is not None and self.max is not None:
            return "%s .. %s %s" % (f(self.min), f(self.max), self.unit)
        if self.min is not None:
            return ">= %s %s" % (f(self.min), self.unit)
        return "<= %s %s" % (f(self.max), self.unit)


def from_dict(d):
    if int(d.get("version", 0)) != 1:
        raise LimitError("unsupported limits version")
    return {lid: Limit(lid, v) for lid, v in (d.get("limits") or {}).items()}


def load(path=DEFAULT_PATH):
    import yaml                     # PyYAML (pip install pyyaml)
    with open(path, encoding="utf-8") as f:
        return from_dict(yaml.safe_load(f))

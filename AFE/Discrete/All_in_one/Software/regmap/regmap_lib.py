"""regmap_lib.py - load and validate aio_regmap.yaml (schema: header of the YAML file)

    import regmap_lib
    rm = regmap_lib.load()            # validated RegMap; raises RegMapError
    reg = rm.blocks["CDR"].reg("CTRL")
    reg.readback(0xFF)                # value read after writing 0xFF (pulse bits read 0)

Used by check_regmap.py (RTL probe), gen_regmap.py (Python / C++ code) and the
tests.  Only PyYAML outside the standard library.
"""
import os
import re

HERE = os.path.dirname(os.path.abspath(__file__))
DEFAULT_YAML = os.path.join(HERE, "aio_regmap.yaml")

ACCESS_REG = ("rw", "ro", "wo")
ACCESS_FIELD = ("rw", "ro", "wo", "pulse")
COMMIT = ("each", "high")
NAME_RE = re.compile(r"^[A-Z][A-Z0-9_]*$")
RTL_PART_RE = re.compile(r"^(?:(?P<z>[0x]):(?P<n>\d+)|g2b\((?P<g>[a-z_][a-z0-9_]*)\)|"
                         r"(?P<p>[a-z_][a-z0-9_]*)(?:\[(?P<m>\d+):(?P<l>\d+)\])?)$")


class RegMapError(Exception):
    pass


def _bits(spec, where):
    s = str(spec)
    m = re.fullmatch(r"(\d+)(?::(\d+))?", s)
    if not m:
        raise RegMapError("%s: bits '%s' is not 'm:l' or 'n'" % (where, s))
    msb = int(m.group(1))
    lsb = int(m.group(2)) if m.group(2) is not None else msb
    if lsb > msb:
        raise RegMapError("%s: bits '%s' has lsb > msb" % (where, s))
    return msb, lsb


def _ascii(text, where):
    if text is not None and not str(text).isascii():
        raise RegMapError("%s: non-ASCII text (generated C++ / Python must stay ASCII)" % where)
    return text


class Field:
    def __init__(self, d, reg):
        where = "%s.%s" % (reg.where, d.get("name", "?"))
        self.where = where
        unknown = set(d) - {"name", "bits", "access", "enum", "unit", "scale", "offset", "action",
                            "zero_reads_as", "doc"}
        if unknown:
            raise RegMapError("%s: unknown keys %s" % (where, sorted(unknown)))
        self.name = d["name"]
        if not NAME_RE.match(self.name):
            raise RegMapError("%s: field name must be UPPER_CASE" % where)
        self.msb, self.lsb = _bits(d["bits"], where)
        self.width = self.msb - self.lsb + 1
        self.mask = ((1 << self.width) - 1) << self.lsb
        self.access = d.get("access", reg.access)
        if self.access not in ACCESS_FIELD:
            raise RegMapError("%s: access '%s'" % (where, self.access))
        self.enum = {int(k): str(v) for k, v in (d.get("enum") or {}).items()}
        for k, v in self.enum.items():
            if not 0 <= k < (1 << self.width):
                raise RegMapError("%s: enum value %d does not fit %d bits" % (where, k, self.width))
            if not NAME_RE.match(v):
                raise RegMapError("%s: enum name '%s' must be UPPER_CASE" % (where, v))
        if len(set(self.enum.values())) != len(self.enum):
            raise RegMapError("%s: enum names must be unique" % where)
        self.unit = _ascii(d.get("unit"), where)
        self.scale = float(d.get("scale", 1.0))
        self.offset = float(d.get("offset", 0.0))
        self.action = d.get("action")
        self.zero_reads_as = d.get("zero_reads_as")
        self.doc = _ascii(d.get("doc", ""), where)
        if self.action is not None and self.access != "pulse":
            raise RegMapError("%s: 'action' only for pulse fields" % where)
        if self.zero_reads_as is not None and self.access != "rw":
            raise RegMapError("%s: 'zero_reads_as' only for rw fields" % where)

    def get(self, value):
        return (value & self.mask) >> self.lsb

    def put(self, value, fv):
        if not 0 <= fv < (1 << self.width):
            raise ValueError("%s: %d does not fit %d bits" % (self.where, fv, self.width))
        return (value & ~self.mask) | (fv << self.lsb)

    def to_unit(self, raw):
        return raw * self.scale + self.offset


class Register:
    def __init__(self, d, block):
        self.where = "%s.%s" % (block.name, d.get("name", "?"))
        where = self.where
        unknown = set(d) - {"name", "addr", "width", "access", "reset", "latched", "commit", "triggers",
                            "triggers_cond", "rtl", "const", "fields", "doc"}
        if unknown:
            raise RegMapError("%s: unknown keys %s" % (where, sorted(unknown)))
        self.name = d["name"]
        if not NAME_RE.match(self.name):
            raise RegMapError("%s: register name must be UPPER_CASE" % where)
        self.addr = int(d["addr"])
        self.width = int(d.get("width", 8))
        if self.width not in (8, 16, 24, 32):
            raise RegMapError("%s: width %d" % (where, self.width))
        self.nbytes = self.width // 8
        self.access = d["access"]
        if self.access not in ACCESS_REG:
            raise RegMapError("%s: access '%s'" % (where, self.access))
        self.latched = bool(d.get("latched", False))
        self.commit = d.get("commit")
        self.triggers = list(d.get("triggers") or [])
        self.triggers_cond = list(d.get("triggers_cond") or [])
        self.rtl = d.get("rtl")
        self.const = d.get("const")
        self.doc = _ascii(d.get("doc", ""), where)
        fl = d.get("fields")
        if fl is None:              # a plain constant register: one field over the width
            fl = [{"name": self.name, "bits": "%d:0" % (self.width - 1), "access": self.access}]
        self.fields = [Field(f, self) for f in fl]
        self.reset = d.get("reset")
        self._check()

    # ---- derived masks ----
    def mask(self, *acc):
        m = 0
        for f in self.fields:
            if f.access in acc:
                m |= f.mask
        return m

    @property
    def rw_mask(self):
        return self.mask("rw")

    def readback(self, written):
        """value read back after writing `written` (rw register; pulse / wo bits read 0)"""
        v = written & self.rw_mask
        for f in self.fields:
            if f.zero_reads_as is not None and f.get(v) == 0:
                v = f.put(v, f.zero_reads_as)
        return v

    def field(self, name):
        for f in self.fields:
            if f.name == name:
                return f
        raise KeyError("%s has no field %s" % (self.where, name))

    @property
    def actions(self):
        return [f for f in self.fields if f.access == "pulse"]

    def _check(self):
        where = self.where
        full = (1 << self.width) - 1
        used = 0
        names = set()
        for f in self.fields:
            if f.msb >= self.width:
                raise RegMapError("%s: field %s beyond the register width" % (where, f.name))
            if used & f.mask:
                raise RegMapError("%s: field %s overlaps another field" % (where, f.name))
            if f.name in names:
                raise RegMapError("%s: duplicate field %s" % (where, f.name))
            used |= f.mask
            names.add(f.name)
            if self.access == "ro" and f.access != "ro":
                raise RegMapError("%s: ro register with %s field %s" % (where, f.access, f.name))
            if self.access == "wo" and f.access not in ("wo", "pulse"):
                raise RegMapError("%s: wo register with %s field %s" % (where, f.access, f.name))
            if self.access == "rw" and f.access == "ro":
                raise RegMapError("%s: ro field %s in an rw register" % (where, f.name))
        if self.access == "rw":
            if self.reset is None:
                raise RegMapError("%s: rw register needs 'reset'" % where)
            self.reset = int(self.reset)
            if self.reset & ~self.rw_mask & full:
                raise RegMapError("%s: reset %Xh has bits outside the rw fields" % (where, self.reset))
            if self.readback(self.reset) != self.reset:
                raise RegMapError("%s: reset %Xh is not a readable value" % (where, self.reset))
        elif self.reset is not None:
            raise RegMapError("%s: 'reset' only for rw registers" % where)
        if self.latched and (self.access != "ro" or self.nbytes == 1):
            raise RegMapError("%s: 'latched' only for multi-byte ro registers" % where)
        if self.commit is not None and (self.access != "rw" or self.nbytes == 1 or self.commit not in COMMIT):
            raise RegMapError("%s: 'commit' only for multi-byte rw registers (each / high)" % where)
        if self.access == "rw" and self.nbytes > 1 and self.commit is None:
            raise RegMapError("%s: multi-byte rw register needs 'commit'" % where)
        if self.access == "ro":
            if (self.const is None) == (self.rtl is None):
                raise RegMapError("%s: ro register needs exactly one of 'const' / 'rtl'" % where)
            if self.const is not None and not 0 <= int(self.const) <= full:
                raise RegMapError("%s: const does not fit" % where)
            if self.rtl is not None:
                parts = self.rtl_parts()
                n = sum(p[1] or 0 for p in parts)
                if all(p[1] is not None for p in parts) and n != self.width:
                    raise RegMapError("%s: rtl parts give %d bits, width is %d" % (where, n, self.width))
        elif self.rtl is not None or self.const is not None:
            raise RegMapError("%s: 'rtl' / 'const' only for ro registers" % where)

    def rtl_parts(self, port_widths=None):
        """[(kind, nbits, port, msb, lsb)] MSB first; kind: zero, x, port, g2b.
        A whole-port part takes its width from port_widths (the RTL); without it,
        a single whole-port part takes the rest of the register, and with several
        their widths stay None."""
        out = []
        for p in self.rtl or []:
            m = RTL_PART_RE.match(str(p))
            if not m:
                raise RegMapError("%s: rtl part '%s'" % (self.where, p))
            if m.group("z"):
                out.append(("zero" if m.group("z") == "0" else "x", int(m.group("n")), None, None, None))
            elif m.group("g"):
                out.append(("g2b", None, m.group("g"), None, None))
            else:
                mm, ll = m.group("m"), m.group("l")
                out.append(("port", None if mm is None else int(mm) - int(ll) + 1, m.group("p"),
                            None if mm is None else int(mm), None if ll is None else int(ll)))
        for i, (k, n, port, m_, l_) in enumerate(out):
            if n is None and port_widths is not None:
                if port not in port_widths:
                    raise RegMapError("%s: rtl port '%s' is not an input of the module" % (self.where, port))
                out[i] = (k, port_widths[port], port, m_, l_)
        unknown = [i for i, q in enumerate(out) if q[1] is None]
        if len(unknown) == 1:
            known = sum(q[1] for q in out if q[1] is not None)
            k, _, port, m_, l_ = out[unknown[0]]
            out[unknown[0]] = (k, self.width - known, port, m_, l_)
        return out


class Block:
    def __init__(self, name, d):
        self.name = name
        unknown = set(d) - {"letter", "id", "sw", "rtl", "addr_bits", "capture", "timing", "doc", "registers"}
        if unknown:
            raise RegMapError("%s: unknown keys %s" % (name, sorted(unknown)))
        self.letter = d["letter"]
        self.id = int(d["id"])
        if self.id != ord(self.letter):
            raise RegMapError("%s: id %02Xh is not the letter '%s'" % (name, self.id, self.letter))
        self.sw = int(d["sw"])
        self.rtl = d["rtl"]
        self.addr_bits = int(d.get("addr_bits", 8))
        self.capture = d.get("capture")
        self.timing = dict(d.get("timing") or {})
        for k, v in self.timing.items():
            if isinstance(v, bool) or not isinstance(v, (int, float)):
                raise RegMapError("%s: timing %s must be a number" % (name, k))
        self.doc = _ascii(d.get("doc", ""), name)
        self.registers = [Register(r, self) for r in d["registers"]]
        self._check()

    def reg(self, name):
        for r in self.registers:
            if r.name == name:
                return r
        raise KeyError("%s has no register %s" % (self.name, name))

    def at(self, addr):
        """(register, byte index) at a byte address, or (None, None); aliases applied"""
        a = addr & ((1 << self.addr_bits) - 1)
        for r in self.registers:
            if r.addr <= a < r.addr + r.nbytes:
                return r, a - r.addr
        return None, None

    def _check(self):
        owner = {}
        names = set()
        for r in self.registers:
            if r.name in names:
                raise RegMapError("%s: duplicate register %s" % (self.name, r.name))
            names.add(r.name)
            for a in range(r.addr, r.addr + r.nbytes):
                if a >= (1 << self.addr_bits):
                    raise RegMapError("%s: beyond the %d decoded address bits" % (r.where, self.addr_bits))
                if a in owner:
                    raise RegMapError("%s: byte %02Xh also belongs to %s" % (r.where, a, owner[a]))
                owner[a] = r.name
        idr = self.registers[0]
        if idr.name != "ID" or idr.addr != 0 or idr.const != self.id:
            raise RegMapError("%s: first register must be ID at 00h with const = id" % self.name)


class RegMap:
    def __init__(self, d, path):
        self.path = path
        self.version = int(d["version"])
        self.protocol = d["protocol"]
        self.blocks = {n: Block(n, b) for n, b in d["blocks"].items()}
        letters = [b.letter for b in self.blocks.values()]
        sws = sorted(b.sw for b in self.blocks.values())
        if len(set(letters)) != len(letters) or sws != list(range(len(sws))):
            raise RegMapError("block letters must be unique and sw 0..n-1")


def load(path=DEFAULT_YAML):
    import yaml
    with open(path) as f:
        d = yaml.safe_load(f)
    return RegMap(d, path)


def from_dict(d, path="<dict>"):
    return RegMap(d, path)


def g2b(g, width):
    b = 0
    for k in range(width - 1, -1, -1):
        bit = ((b >> (k + 1)) & 1) ^ ((g >> k) & 1) if k < width - 1 else (g >> k) & 1
        b |= bit << k
    return b

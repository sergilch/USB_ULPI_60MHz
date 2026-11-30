"""afebench.regmap - register maps of the four block controllers at run time

Built from the generated regmap_gen.py (source: Software/regmap/aio_regmap.yaml,
checked against the RTL by check_regmap.py), so the prototype needs no PyYAML.

    from afebench.regmap import BLOCKS, block_by_letter
    cdr = BLOCKS["CDR"]
    ctrl = cdr.reg("CTRL")
    v = ctrl.field("CSRC").put(ctrl.reset, ctrl.field("CSRC").code("EXT"))
    ctrl.rmw_base(v)      # value to write back in a read-modify-write: pulse bits cleared
"""
from .regmap_gen import REGMAP

PROTOCOL = REGMAP["protocol"]


class Field:
    def __init__(self, d):
        self.__dict__.update(d)
        self.width = self.msb - self.lsb + 1
        self.mask = ((1 << self.width) - 1) << self.lsb

    def get(self, value):
        return (value & self.mask) >> self.lsb

    def put(self, value, fv):
        if not 0 <= fv < (1 << self.width):
            raise ValueError("%s: %d does not fit %d bits" % (self.name, fv, self.width))
        return (value & ~self.mask) | (fv << self.lsb)

    def code(self, enum_name):
        for k, v in self.enum.items():
            if v == enum_name:
                return k
        raise KeyError("%s has no value %s" % (self.name, enum_name))

    def label(self, raw):
        return self.enum.get(raw, str(raw))

    def to_unit(self, raw):
        return raw * self.scale + self.offset

    def from_unit(self, x):
        raw = int(round((x - self.offset) / self.scale))
        return max(0, min((1 << self.width) - 1, raw))

    def __repr__(self):
        return "<Field %s [%d:%d] %s>" % (self.name, self.msb, self.lsb, self.access)


class Register:
    def __init__(self, d):
        fields = d.pop("fields")
        self.__dict__.update(d)
        self.nbytes = self.width // 8
        self.fields = [Field(f) for f in fields]

    def field(self, name):
        for f in self.fields:
            if f.name == name:
                return f
        raise KeyError("%s has no field %s" % (self.name, name))

    def _mask(self, *acc):
        m = 0
        for f in self.fields:
            if f.access in acc:
                m |= f.mask
        return m

    @property
    def rw_mask(self):
        return self._mask("rw")

    @property
    def pulse_mask(self):
        return self._mask("pulse")

    def readback(self, written):
        """value read back after writing `written` (pulse / wo bits read 0)"""
        v = written & self.rw_mask
        for f in self.fields:
            if f.zero_reads_as is not None and f.get(v) == 0:
                v = f.put(v, f.zero_reads_as)
        return v

    def rmw_base(self, value):
        """the stored part of a value: what a read-modify-write may write back"""
        return value & self.rw_mask

    def decode(self, value):
        return {f.name: f.get(value) for f in self.fields}

    def to_bytes(self, value):
        return [(value >> (8 * k)) & 0xFF for k in range(self.nbytes)]

    def write_order(self):
        """byte offsets in write order: low first, so a 'high' commit sees the whole value"""
        return list(range(self.nbytes))

    def __repr__(self):
        return "<Register %s %02Xh %d bit %s>" % (self.name, self.addr, self.width, self.access)


class Block:
    def __init__(self, name, d):
        regs = d.pop("registers")
        self.__dict__.update(d)
        self.name = name
        self.registers = [Register(dict(r)) for r in regs]
        self._by_name = {r.name: r for r in self.registers}

    def reg(self, name):
        return self._by_name[name]

    def at(self, addr):
        """(register, byte index) at a byte address (4-bit decode aliases applied) or (None, None)"""
        a = addr & ((1 << self.addr_bits) - 1)
        for r in self.registers:
            if r.addr <= a < r.addr + r.nbytes:
                return r, a - r.addr
        return None, None

    def __repr__(self):
        return "<Block %s '%s' SW=%d>" % (self.name, self.letter, self.sw)


def _build():
    import copy
    data = copy.deepcopy(REGMAP["blocks"])
    return {n: Block(n, d) for n, d in data.items()}


BLOCKS = _build()


def block_by_letter(letter):
    for b in BLOCKS.values():
        if b.letter == letter:
            return b
    return None


def block_by_id(id_byte):
    for b in BLOCKS.values():
        if b.id == id_byte:
            return b
    return None

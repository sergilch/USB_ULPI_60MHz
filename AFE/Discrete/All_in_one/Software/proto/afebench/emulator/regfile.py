"""afebench.emulator.regfile - the UART register file of one block controller

Generic over the register map (afebench.regmap) and faithful to tx_ctrl /
rx_ctrl / pll_ctrl / cdr_ctrl as checked by Software/regmap/check_regmap.py:

  * command state machine: W addr data / R addr / (RX only) D off_l off_h n_l n_h;
    other bytes in state 0 are ignored
  * decoded address bits (TX: addr[3:0], so 10h..FFh alias 00h..0Fh)
  * rw bytes stored as the register's readback value (pulse bits not stored,
    zero_reads_as applied); ro / unmapped writes ignored; wo / unmapped read 00h
  * multi-byte ro registers: reading the low byte latches the whole value into
    ONE hold register shared by the block; higher bytes return hold bytes
  * events per write: `triggers` (every byte, or the highest byte for
    commit "high"), pulse-field `action`s when the bit is written 1
  * a reply is dropped if the UART transmitter is still busy (single-pulse tx_go)
  * during a dump the controller ignores every received byte (d_busy)
  * DUMP_CRC (FW-7): CRC-16 of the dump arguments and data; with
    faults.old_fw (bitstream without FW-1 / 3 / 7) DUMP_CRC and FEAT read 0

Behaviour (read-only values, side effects) comes from a model object with
    advance(t), ro_value(reg_name, t), on_write(reg, old, new, k, byte, t),
    on_wo(reg, byte, t), on_pulse(field, t), dump_word(index)
"""
import binascii


class RegFile:
    def __init__(self, block, model=None, baud=921600):
        self.block = block
        self.model = model
        self.bt = 10.0 / baud
        self.addr_mask = (1 << block.addr_bits) - 1
        self.cmds = {0x57: "W", 0x52: "R"}
        if block.capture:
            self.cmds[0x44] = "D"
        self.store = {r.name: r.reset for r in block.registers if r.access == "rw"}
        self.events = {}
        self.cst = 0
        self.cmd = None
        self.addr = 0
        self.args = []
        self.hold = 0
        self.dcrc = 0xFFFF
        self.tx_busy_until = 0.0
        self.d_busy_until = 0.0
        self.dropped_replies = 0
        self.ignored_bytes = 0

    # ---- helpers for models ----
    def get(self, reg):
        return self.store[reg]

    def f(self, reg, field):
        r = self.block.reg(reg)
        return r.field(field).get(self.store[reg])

    def set_field(self, reg, field, v):
        r = self.block.reg(reg)
        self.store[reg] = r.readback(r.field(field).put(self.store[reg], v))

    def event(self, name):
        self.events[name] = self.events.get(name, 0) + 1

    # ---- UART ----
    def rx_byte(self, b, t):
        """byte b fully received at time t -> [(t_arrival_at_pc, byte), ...]"""
        if t < self.d_busy_until:
            self.ignored_bytes += 1
            return []
        if self.cst == 0:
            c = self.cmds.get(b)
            if c is not None:
                self.cmd, self.cst, self.args = c, 1, []
            return []
        if self.cmd == "W":
            if self.cst == 1:
                self.addr, self.cst = b, 2
                return []
            self.cst = 0
            self._write(self.addr, b, t)
            return []
        if self.cmd == "R":
            self.cst = 0
            v = self._read(b, t)
            return self._reply([v], t)
        # dump: off_l off_h n_l n_h
        self.args.append(b)
        if len(self.args) < 4:
            return []
        self.cst = 0
        off = self.args[0] | self.args[1] << 8
        n = self.args[2] | self.args[3] << 8
        out = []
        for i in range(n):
            w = self.model.dump_word(off + i) if self.model else 0
            out += [(w >> (8 * k)) & 0xFF for k in range(4)]
        self.dcrc = binascii.crc_hqx(bytes(self.args) + bytes(out), 0xFFFF)
        items = self._reply(out, t, force=True)
        if items:
            self.d_busy_until = items[-1][0]
        return items

    def _reply(self, data, t, force=False):
        if not force and t < self.tx_busy_until:
            self.dropped_replies += len(data)
            return []
        start = max(t, self.tx_busy_until)
        items = [(start + (i + 1) * self.bt, d) for i, d in enumerate(data)]
        if items:
            self.tx_busy_until = items[-1][0]
        return items

    def _read(self, addr, t):
        a = addr & self.addr_mask
        r, k = self.block.at(a)
        if r is None or r.access == "wo":
            return 0
        if r.access == "rw":
            return (self.store[r.name] >> (8 * k)) & 0xFF
        if r.name in ("DUMP_CRC", "FEAT") and self.model and self.model.board.faults.old_fw:
            return 0
        if r.name == "DUMP_CRC":
            return (self.dcrc >> (8 * k)) & 0xFF
        if r.const is not None:
            return (int(r.const) >> (8 * k)) & 0xFF
        if r.latched:
            if k == 0:
                if self.model:
                    self.model.advance(t)
                self.hold = self.model.ro_value(r.name, t) & ((1 << r.width) - 1)
                return self.hold & 0xFF
            return (self.hold >> (8 * k)) & 0xFF
        if self.model:
            self.model.advance(t)
        return (self.model.ro_value(r.name, t) >> (8 * k)) & 0xFF if self.model else 0

    def _write(self, addr, b, t):
        r, k = self.block.at(addr & self.addr_mask)
        if r is None or r.access == "ro":
            return
        if self.model:
            self.model.advance(t)
        if r.access == "wo":
            for name in r.triggers:
                self.event(name)
            if self.model:
                self.model.on_wo(r, b, t)
            return
        old = self.store[r.name]
        raw = (old & ~(0xFF << (8 * k))) | (b << (8 * k))
        new = r.readback(raw)
        self.store[r.name] = new
        if r.triggers and (r.commit != "high" or k == r.nbytes - 1):
            for name in r.triggers:
                self.event(name)
        if self.model:
            self.model.on_write(r, old, new, k, b, t)
        for f in r.fields:
            if f.access == "pulse" and (raw & f.mask):
                if f.action:
                    self.event(f.action)
                if self.model:
                    self.model.on_pulse(f, t)

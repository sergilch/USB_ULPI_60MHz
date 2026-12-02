"""afebench.protocol - the W / R / D protocol of the block controllers (SOFTWARE_PLAN.md 4.2)

    link = Link(transport)
    blk = link.identify()                          # regmap Block of the selected block
    vals = link.read_regs(blk, ["STATUS", "FCNT"]) # one guarded batch
    link.write_reg(blk, "DACA", 2650, verify=True)
    link.pulse(blk, "CTRL", "CLR")
    words = link.dump(0, 8192, verify=True)        # RX capture buffer

Rules implemented here:
 1. batching: n reads go out as one write of 2n bytes, the reply is n bytes
 2. block-ID guard: every batch starts and ends with R 00; a different letter
    raises BlockMismatch (switches flipped), a garbled guard is a link error
 3. multi-byte registers: low byte first, consecutively (the latch)
 4. writes: whole frames in one write; optional read-back verification;
    pulse bits never written back in a read-modify-write
 5. dump: exclusive, chunked, short chunks re-read, optional verified mode
    (DUMP_CRC of the FPGA; bitstreams without it: every chunk read twice)
 6. resync after an error: purge, wait > 17.5 ms (the FPGA drops a cut frame,
    and the select settles), read ID
 7. select(block): block select over the UART (FW-1); False on an old bitstream
Reads are retried after a resync (they are idempotent); writes are not.
"""
import binascii
import struct
import threading

from . import regmap

READ, WRITE, DUMP = 0x52, 0x57, 0x44
SETTLE_S = regmap.PROTOCOL["select_settle_us"] * 1e-6
CMD_TIMEOUT_S = regmap.PROTOCOL["cmd_timeout_us"] * 1e-6
SELECT = bytes([regmap.PROTOCOL["cmd_select"], regmap.PROTOCOL["select_magic"]])


class LinkError(IOError):
    pass


class LinkTimeout(LinkError):
    pass


class BlockMismatch(LinkError):
    def __init__(self, expected, got):
        self.expected, self.got = expected, got
        g = regmap.block_by_id(got)
        super().__init__("block %s expected, the UART is on %s (SW1:SW0 changed?)" %
                         (expected.name, g.name if g else "ID %02Xh" % got))


class VerifyError(LinkError):
    pass


class Link:
    MAX_BATCH = 256                         # reads per batch (512 bytes out)

    def __init__(self, transport, latency=0.05, retries=2, chunk=1024):
        self.t = transport
        self.clock = transport.clock
        self.bt = 10.0 / transport.baud
        self.latency = latency              # USB adapter allowance per transfer
        self.retries = retries
        self.chunk = chunk
        self.lock = threading.RLock()
        self.stats = dict(batches=0, reads=0, writes=0, bytes_out=0, bytes_in=0,
                          timeouts=0, resyncs=0, retries=0, dumps=0, dump_rereads=0)

    # ------------------------------------------------------------ low level
    def _send(self, data):
        self.t.write(data)
        self.stats["bytes_out"] += len(data)

    def _recv(self, n, sent=0):
        timeout = (n + sent) * self.bt * 1.1 + self.latency
        got = self.t.read(n, timeout)
        self.stats["bytes_in"] += len(got)
        if len(got) < n:
            self.stats["timeouts"] += 1
            raise LinkTimeout("%d of %d bytes" % (len(got), n))
        return got

    def resync(self):
        """purge, wait for the select to settle, read the ID (up to 3 times) -> id byte"""
        with self.lock:
            self.stats["resyncs"] += 1
            last = None
            for _ in range(3):
                self.t.flush_input()
                self.clock.sleep(max(SETTLE_S, CMD_TIMEOUT_S) * 1.1)
                self.t.flush_input()
                self._send(bytes([READ, 0x00]))
                try:
                    got = self._recv(1, 2)
                except LinkTimeout as e:
                    last = e
                    continue
                if regmap.block_by_id(got[0]):
                    return got[0]
                last = LinkError("unknown ID %02Xh" % got[0])
            raise last or LinkError("resync failed")

    # ------------------------------------------------------------ block select (FW-1)
    def select(self, block):
        """selects `block` over the UART and checks its ID; False: not possible
        (bitstream without FW-1, dead link), the switches have to be used"""
        frame = SELECT + bytes([regmap.PROTOCOL["select_base"] + block.sw, READ, 0x00])
        with self.lock:
            for attempt in range(2):
                try:
                    self._send(frame)
                    return self._recv(1, len(frame))[0] == block.id
                except LinkTimeout:
                    if attempt:
                        return False
                try:
                    self.resync()
                except LinkError:
                    return False
        return False

    def select_release(self):
        """back to SW1:SW0 (takes effect after select_settle_us of quiet lines)"""
        with self.lock:
            self._send(SELECT + bytes([regmap.PROTOCOL["select_release"]]))

    # ------------------------------------------------------------ reads
    def read_id(self):
        with self.lock:
            self._send(bytes([READ, 0x00]))
            return self._recv(1, 2)[0]

    def identify(self):
        """regmap Block of the selected block (resync on a link error)"""
        with self.lock:
            try:
                i = self.read_id()
            except LinkTimeout:
                i = self.resync()
            b = regmap.block_by_id(i)
            if b is None:
                i = self.resync()
                b = regmap.block_by_id(i)
            return b

    def read_bytes(self, block, addrs, guard=True):
        """one batch per MAX_BATCH addresses; returns the bytes in order"""
        for a in addrs:
            if a >> block.addr_bits:
                raise ValueError("%s decodes %d address bits: %02Xh would alias" % (block.name, block.addr_bits, a))
        out = bytearray()
        with self.lock:
            for i in range(0, len(addrs), self.MAX_BATCH):
                out += self._batch(block, addrs[i:i + self.MAX_BATCH], guard)
        return bytes(out)

    def _batch(self, block, addrs, guard):
        seq = ([0x00] if guard else []) + list(addrs) + ([0x00] if guard else [])
        frame = bytes(x for a in seq for x in (READ, a))
        for attempt in range(self.retries + 1):
            try:
                self._send(frame)
                got = self._recv(len(seq), len(frame))
                self.stats["batches"] += 1
                self.stats["reads"] += len(addrs)
                if guard and (got[0] != block.id or got[-1] != block.id):
                    bad = got[0] if got[0] != block.id else got[-1]
                    if regmap.block_by_id(bad) and got[0] == got[-1]:
                        raise BlockMismatch(block, bad)
                    raise LinkError("garbled guard %02Xh / %02Xh" % (got[0], got[-1]))
                return got[1:-1] if guard else got
            except BlockMismatch:
                raise
            except LinkError:
                if attempt == self.retries:
                    raise
                self.stats["retries"] += 1
                i = self.resync()
                if guard and i != block.id:
                    raise BlockMismatch(block, i)
        raise LinkError("unreachable")

    def read_regs(self, block, names, guard=True):
        """{name: value} for registers of one block, one guarded batch"""
        regs = [block.reg(n) if isinstance(n, str) else n for n in names]
        addrs = []
        for r in regs:
            addrs += [r.addr + k for k in range(r.nbytes)]          # low byte first: latch
        raw = self.read_bytes(block, addrs, guard)
        vals, i = {}, 0
        for r in regs:
            vals[r.name] = int.from_bytes(raw[i:i + r.nbytes], "little")
            i += r.nbytes
        return vals

    def read_reg(self, block, name):
        return self.read_regs(block, [name])[name if isinstance(name, str) else name.name]

    # ------------------------------------------------------------ writes
    def write_raw(self, addr, data):
        with self.lock:
            self._send(bytes([WRITE, addr & 0xFF, data & 0xFF]))
            self.stats["writes"] += 1

    def write_reg(self, block, name, value, verify=False):
        r = block.reg(name) if isinstance(name, str) else name
        if r.access == "ro":
            raise ValueError("%s.%s is read-only" % (block.name, r.name))
        if not 0 <= value < (1 << r.width):
            raise ValueError("%s.%s: %d does not fit %d bits" % (block.name, r.name, value, r.width))
        frame = bytearray()
        for k in r.write_order():
            frame += bytes([WRITE, r.addr + k, (value >> (8 * k)) & 0xFF])
        with self.lock:
            self._send(frame)
            self.stats["writes"] += r.nbytes
            if verify and r.access == "rw":
                got = self.read_reg(block, r)
                want = r.readback(value)
                if got != want:
                    raise VerifyError("%s.%s: wrote %Xh, read %Xh (expected %Xh)" % (block.name, r.name, value, got, want))

    def write_fields(self, block, name, verify=False, **fields):
        """read-modify-write of named fields (enum names or numbers); pulse bits cleared"""
        r = block.reg(name)
        with self.lock:
            cur = r.rmw_base(self.read_reg(block, r)) if r.access == "rw" else 0
            v = cur
            for fname, fv in fields.items():
                f = r.field(fname)
                if f.access == "pulse":
                    raise ValueError("%s is a pulse field: use pulse()" % fname)
                v = f.put(v, f.code(fv) if isinstance(fv, str) else int(fv))
            self.write_reg(block, r, v, verify)
            return v

    def pulse(self, block, name, field):
        """write a pulse bit once, the stored bits unchanged"""
        r = block.reg(name)
        f = r.field(field)
        if f.access != "pulse":
            raise ValueError("%s.%s is not a pulse field" % (name, field))
        with self.lock:
            cur = r.rmw_base(self.read_reg(block, r))
            self.write_reg(block, r, cur | f.mask)

    # ------------------------------------------------------------ dump (RX)
    def dump(self, off, n, verify=False, chunk=None, block=None):
        """n 32-bit words of the capture buffer from word `off` (see rx_ctrl)"""
        block = block or regmap.BLOCKS["RX"]
        chunk = chunk or self.chunk
        words = []
        with self.lock:
            if self.read_id() != block.id:
                i = self.resync()
                if i != block.id:
                    raise BlockMismatch(block, i)
            self.stats["dumps"] += 1
            crc = verify and bool(self.read_reg(block, "FEAT") & 1)
            pos = 0
            while pos < n:
                c = min(chunk, n - pos)
                words += self._dump_chunk(block, off + pos, c, verify, crc)
                pos += c
        return words

    def _dump_chunk(self, block, off, n, verify, crc):
        frame = bytes([DUMP, off & 0xFF, (off >> 8) & 0xFF, n & 0xFF, (n >> 8) & 0xFF])
        prev = None
        for attempt in range(2 * self.retries + 3):
            self._send(frame)
            try:
                raw = self._recv(4 * n, len(frame))
            except LinkTimeout:
                self.stats["dump_rereads"] += 1
                self.t.flush_input()
                self.clock.sleep(2e-3)
                prev = None
                continue
            ws = [int.from_bytes(raw[4 * i:4 * i + 4], "little") for i in range(n)]
            if not verify:
                return ws
            if crc:                         # one pass: the FPGA's CRC of arguments + data
                if self.read_reg(block, "DUMP_CRC") == binascii.crc_hqx(frame[1:] + bytes(raw), 0xFFFF):
                    return ws
                self.stats["dump_rereads"] += 1
                continue
            if prev == ws:
                return ws
            if prev is not None:
                self.stats["dump_rereads"] += 1
            prev = ws
        raise LinkError("dump of %d words at %d failed" % (n, off))

    # ------------------------------------------------------------ link check (C7)
    def link_check(self, n=1000):
        """round trip of one read and of a 64-read batch, n reads for errors"""
        blk = self.identify()
        t0 = self.clock.now()
        self.read_id()
        rtt1 = self.clock.now() - t0
        t0 = self.clock.now()
        self.read_bytes(blk, [0] * 64, guard=False)
        rtt64 = self.clock.now() - t0
        errors = 0
        done = 0
        while done < n:
            k = min(self.MAX_BATCH, n - done)
            try:
                got = self.read_bytes(blk, [0] * k, guard=False)
                errors += sum(1 for x in got if x != blk.id)
            except LinkError:
                errors += k
            done += k
        return dict(block=blk.name, rtt_one_ms=rtt1 * 1e3, rtt_batch64_ms=rtt64 * 1e3,
                    reads=n, errors=errors, reads_per_s=64 / rtt64 if rtt64 > 0 else float("inf"))

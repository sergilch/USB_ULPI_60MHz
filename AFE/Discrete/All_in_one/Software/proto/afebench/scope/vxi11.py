"""afebench.scope.vxi11 - minimal VXI-11 client (ONC RPC over TCP), standard library only

Core channel: create_link, device_write, device_read, destroy_link.  No abort channel, no
SRQ, no locks.  The instrument's port comes from its port mapper (TCP 111) unless `port`
is given.
"""
import socket
import struct
import time

CORE, CORE_VERS = 0x0607AF, 1
PMAP, PMAP_VERS, GETPORT = 100000, 2, 3
CREATE_LINK, DEVICE_WRITE, DEVICE_READ, DESTROY_LINK = 10, 11, 12, 23
END = 8                         # device_write flag: last byte of the message
REASON_END = 4                  # device_read reason: END seen
ERRORS = {1: "syntax error", 3: "device not accessible", 4: "invalid link", 5: "parameter error",
          6: "channel not established", 8: "operation not supported", 9: "out of resources",
          11: "device locked by another link", 12: "no lock held", 15: "I/O timeout", 17: "I/O error",
          21: "invalid address", 23: "abort", 29: "channel already established"}


class Vxi11Error(Exception):
    pass


def opaque(b):
    return struct.pack(">I", len(b)) + b + bytes(-len(b) % 4)


class Rpc:
    def __init__(self, host, port, prog, vers, timeout):
        self.prog, self.vers, self.xid = prog, vers, 0
        self.s = socket.create_connection((host, port), timeout)

    def _recv(self, n, end):
        out = bytearray()
        while len(out) < n:
            left = end - time.monotonic()
            if left <= 0:
                raise socket.timeout("timed out")
            self.s.settimeout(left)
            b = self.s.recv(min(n - len(out), 1 << 16))
            if not b:
                raise Vxi11Error("connection closed by the instrument")
            out += b
        return bytes(out)

    def call(self, proc, args, timeout):
        self.xid += 1
        m = struct.pack(">10I", self.xid, 0, 2, self.prog, self.vers, proc, 0, 0, 0, 0) + args
        end = time.monotonic() + timeout
        self.s.settimeout(timeout)
        self.s.sendall(struct.pack(">I", 0x80000000 | len(m)) + m)
        r, last = b"", False
        while not last:
            h, = struct.unpack(">I", self._recv(4, end))
            last = bool(h >> 31)
            r += self._recv(h & 0x7FFFFFFF, end)
        if len(r) < 24:
            raise Vxi11Error("short RPC reply")
        xid, kind, stat, _, vlen = struct.unpack(">5I", r[:20])
        if (xid, kind) != (self.xid, 1):
            raise Vxi11Error("RPC reply does not match the call")
        if stat:
            raise Vxi11Error("RPC call rejected")
        p = 20 + vlen + (-vlen % 4)
        ok, = struct.unpack(">I", r[p:p + 4])
        if ok:
            raise Vxi11Error("RPC call failed (accept status %d)" % ok)
        return r[p + 4:]

    def close(self):
        self.s.close()


class Vxi11:
    """write(str), read() -> bytes, query(str) -> str"""

    def __init__(self, host, device="inst0", port=None, timeout=10.0):
        self.timeout, self.rpc = timeout, None
        try:
            if port is None:
                pm = Rpc(host, 111, PMAP, PMAP_VERS, timeout)
                try:
                    port, = struct.unpack(">I", pm.call(GETPORT, struct.pack(">4I", CORE, CORE_VERS, 6, 0), timeout)[:4])
                finally:
                    pm.close()
                if not port:
                    raise Vxi11Error("no VXI-11 service registered on %s (is its LAN server on?)" % host)
            self.rpc = Rpc(host, port, CORE, CORE_VERS, timeout)
            r = self._call(CREATE_LINK, struct.pack(">3I", 1, 0, 0) + opaque(device.encode("ascii")), timeout)
            self.lid, _, size = struct.unpack(">3I", r[:12])
        except (OSError, struct.error) as e:
            self._drop()
            raise Vxi11Error("cannot connect to %s: %s" % (host, e)) from e
        except Vxi11Error:
            self._drop()
            raise
        self.chunk = max(64, min(size, 1 << 16))

    def _drop(self):
        if self.rpc:
            self.rpc.close()
            self.rpc = None

    def _call(self, proc, args, timeout):
        if self.rpc is None:
            raise Vxi11Error("link is closed")
        try:
            r = self.rpc.call(proc, args, timeout)
            err, = struct.unpack(">I", r[:4])
        except (OSError, struct.error) as e:
            self._drop()                        # a late reply must not answer the next call
            raise Vxi11Error("connection to the instrument lost: %s" % e) from e
        if err:
            raise Vxi11Error("VXI-11 error %d (%s)" % (err, ERRORS.get(err, "unknown")))
        return r[4:]

    def write(self, text):
        b, ms = text.encode("ascii") + b"\n", int(1000 * self.timeout)
        while b:
            part = b[:self.chunk]
            flags = END if len(part) == len(b) else 0
            r = self._call(DEVICE_WRITE, struct.pack(">4I", self.lid, ms, 0, flags) + opaque(part), self.timeout + 5)
            n, = struct.unpack(">I", r[:4])
            if not 0 < n <= len(part):
                raise Vxi11Error("instrument accepted %d of %d bytes" % (n, len(part)))
            b = b[n:]

    def read(self):
        out, ms = bytearray(), int(1000 * self.timeout)
        while True:
            r = self._call(DEVICE_READ, struct.pack(">6I", self.lid, 1 << 16, ms, 0, 0, 0), self.timeout + 5)
            reason, n = struct.unpack(">2I", r[:8])
            out += r[8:8 + n]
            if reason & REASON_END:
                return bytes(out)
            if not n:
                raise Vxi11Error("empty read without END")

    def query(self, text):
        self.write(text)
        return self.read().decode("latin-1").strip()

    def close(self):
        if self.rpc:
            try:
                self._call(DESTROY_LINK, struct.pack(">I", self.lid), 2.0)
            except Vxi11Error:
                pass
            self._drop()

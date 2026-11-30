"""shared helpers of the prototype tests"""
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
PROTO = os.path.normpath(os.path.join(HERE, ".."))
REGMAP_DIR = os.path.normpath(os.path.join(PROTO, "..", "regmap"))
for p in (PROTO, REGMAP_DIR):
    if p not in sys.path:
        sys.path.insert(0, p)

from afebench.emulator import AioBoard  # noqa: E402
from afebench.protocol import Link  # noqa: E402
from afebench.transport import EmulatorTransport, Transport  # noqa: E402


def emu(block="TX", **kw):
    """(board, transport, link) with the switches on `block`"""
    board = AioBoard(sw=AioBoard.ORDER.index(block), **kw)
    t = EmulatorTransport(board)
    return board, t, Link(t)


class Tap(Transport):
    """wraps a transport; on_write / on_read may alter the bytes (fault injection)"""

    def __init__(self, inner, on_write=None, on_read=None):
        self.inner = inner
        self.baud = inner.baud
        self.clock = inner.clock
        self.name = "tap"
        self.on_write, self.on_read = on_write, on_read
        self.writes = []

    def write(self, data):
        data = bytes(data)
        if self.on_write:
            data = self.on_write(data)
        self.writes.append(data)
        self.inner.write(data)

    def read(self, n, timeout):
        got = self.inner.read(n, timeout)
        return self.on_read(got) if self.on_read else got

    def flush_input(self):
        self.inner.flush_input()

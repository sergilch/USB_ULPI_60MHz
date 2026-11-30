"""transport: virtual line timing, record / replay"""
import json
import os
import tempfile
import unittest

from util import emu  # noqa: F401  (sets sys.path)

from afebench.emulator import AioBoard
from afebench.transport import (EmulatorTransport, RecordingTransport, ReplayMismatch, ReplayTransport,
                                VirtualClock, byte_time)


class Timing(unittest.TestCase):
    def test_read_costs_three_byte_times(self):
        t = EmulatorTransport(AioBoard(sw=0))
        t.write(b"\x52\x00")
        self.assertEqual(t.read(1, 0.1), b"T")
        self.assertAlmostEqual(t.clock.now(), 3 * byte_time(921600), places=9)

    def test_short_read_waits_for_the_timeout(self):
        t = EmulatorTransport(AioBoard(sw=0))
        t.write(b"\x57\x0D\x02")                       # a write: no reply
        self.assertEqual(t.read(1, 0.05), b"")
        self.assertAlmostEqual(t.clock.now(), 3 * byte_time(921600) + 0.05, places=9)

    def test_usb_latency(self):
        t = EmulatorTransport(AioBoard(sw=0), usb_latency=0.002)
        t.write(b"\x52\x00")
        self.assertEqual(t.read(1, 0.001), b"")         # not there yet
        self.assertEqual(t.read(1, 0.01), b"T")

    def test_unplugged(self):
        t = EmulatorTransport(AioBoard(sw=0))
        t.connected = False
        with self.assertRaises(IOError):
            t.write(b"\x52\x00")

    def test_virtual_clock(self):
        c = VirtualClock()
        c.sleep(1.5)
        c.advance_to(1.0)
        self.assertEqual(c.now(), 1.5)


class RecordReplay(unittest.TestCase):
    def session(self, t):
        t.write(b"\x52\x00")
        a = t.read(1, 0.1)
        t.clock.sleep(0.01)
        t.write(b"\x57\x0D\x02\x52\x0D")
        return a + t.read(1, 0.1)

    def test_roundtrip(self):
        rec = RecordingTransport(EmulatorTransport(AioBoard(sw=0)))
        got = self.session(rec)
        self.assertEqual(got, b"T\x02")
        path = os.path.join(tempfile.mkdtemp(), "t.json")
        rec.save(path, meta={"what": "test"})
        with open(path) as f:
            self.assertEqual(json.load(f)["meta"]["what"], "test")
        rp = ReplayTransport(path)
        self.assertEqual(self.session(rp), b"T\x02")
        self.assertTrue(rp.done)

    def test_mismatch(self):
        rec = RecordingTransport(EmulatorTransport(AioBoard(sw=0)))
        self.session(rec)
        rp = ReplayTransport({"events": rec.events})
        rp.write(b"\x52\x00")
        rp.read(1, 0.1)
        with self.assertRaises(ReplayMismatch):
            rp.write(b"\x57\x0D\x03\x52\x0D")


if __name__ == "__main__":
    unittest.main()

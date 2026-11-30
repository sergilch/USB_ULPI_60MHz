"""test_limits.py - afebench.limits and shared/limits/aio_limits.yaml (stdlib unittest)

    python3 -m unittest discover -s tests -t .      (in Software/proto)
"""
import os
import sys
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))

from afebench import limits  # noqa: E402


class LimitsFile(unittest.TestCase):
    def test_loads_and_validates(self):
        lim = limits.load()
        self.assertGreater(len(lim), 50)
        for blk in ("usb.", "tx.", "rx.", "pll.", "cdr.", "link."):
            self.assertTrue(any(k.startswith(blk) for k in lim), blk)

    def test_usb_values(self):
        lim = limits.load()
        self.assertEqual((lim["usb.hs.vhssq"].min, lim["usb.hs.vhssq"].max), (100, 150))
        self.assertEqual((lim["usb.hs.vhsdsc"].min, lim["usb.hs.vhsdsc"].max), (525, 625))
        self.assertEqual(lim["usb.hs.thsr"].min, 500)

    def test_board_limits_inside_usb(self):
        """a board limit must not be looser than the USB limit it implements"""
        lim = limits.load()
        for board, usb in (("rx.squelch.trip", "usb.hs.vhssq"), ("rx.disc.trip", "usb.hs.vhsdsc"),
                           ("tx.fsls.vcrs", "usb.fsls.vcrs")):
            self.assertGreaterEqual(lim[board].min, lim[usb].min, board)
            self.assertLessEqual(lim[board].max, lim[usb].max, board)


class Verdicts(unittest.TestCase):
    def setUp(self):
        self.lim = limits.load()

    def test_two_sided(self):
        v = self.lim["pll.vco.v480"]
        self.assertEqual(v.verdict(3.0), limits.PASS)
        self.assertEqual(v.verdict(3.55), limits.MARGINAL)
        self.assertEqual(v.verdict(2.55), limits.MARGINAL)
        self.assertEqual(v.verdict(3.7), limits.FAIL)
        self.assertEqual(v.verdict(None), limits.FAIL)
        self.assertEqual(v.verdict(float("nan")), limits.FAIL)
        self.assertEqual(v.window(), "2.5 .. 3.6 V")

    def test_one_sided(self):
        self.assertEqual(self.lim["cdr.packets.sync_lost"].verdict(8), limits.PASS)
        self.assertEqual(self.lim["cdr.packets.sync_lost"].verdict(9), limits.FAIL)
        self.assertEqual(self.lim["usb.hs.thsr"].verdict(499), limits.FAIL)
        self.assertEqual(self.lim["usb.hs.thsr"].window(), ">= 500 ps")

    def test_info(self):
        self.assertEqual(self.lim["pll.vco.kvco"].verdict(5), limits.INFO)


class Schema(unittest.TestCase):
    def bad(self, entry, msg):
        with self.assertRaisesRegex(limits.LimitError, msg):
            limits.from_dict({"version": 1, "limits": {"x.y": entry}})

    def test_errors(self):
        base = {"desc": "d", "unit": "V", "kind": "limit", "src": "s"}
        self.bad(dict(base), "needs min")
        self.bad(dict(base, min=2, max=1), "min > max")
        self.bad(dict(base, min=1, max=2, exp_min=0.5), "inside min..max")
        self.bad(dict(base, kind="info", min=1), "typ only")
        self.bad(dict(base, max=1, **{"no function": None}), "unknown keys")
        self.bad(dict(base, max="1"), "must be a number")
        self.bad({"unit": "V", "kind": "limit", "src": "s", "max": 1}, "'desc' missing")
        with self.assertRaisesRegex(limits.LimitError, "dotted lower case"):
            limits.from_dict({"version": 1, "limits": {"Bad": dict(base, max=1)}})


if __name__ == "__main__":
    unittest.main()

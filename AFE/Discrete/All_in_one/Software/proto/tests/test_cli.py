"""afebench_cli.py on the emulator: status / regs / set / pulse / raw / capture for every block"""
import contextlib
import io
import os
import tempfile
import unittest

from util import PROTO  # noqa: F401  (sets sys.path)

import afebench_cli as cli


def run(*argv):
    out, err = io.StringIO(), io.StringIO()
    with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
        rc = cli.main(list(argv))
    return rc, out.getvalue(), err.getvalue()


class Cli(unittest.TestCase):
    def test_id_every_block(self):
        for sw, name in enumerate(("TX", "RX", "PLL", "CDR")):
            rc, out, _ = run("emu:%d" % sw, "id")
            self.assertEqual(rc, 0)
            self.assertIn("block: %s" % name, out)

    def test_status_and_regs_every_block(self):
        for sw in range(4):
            for cmd in ("status", "regs"):
                rc, out, _ = run("emu:%d" % sw, cmd)
                self.assertEqual(rc, 0, (sw, cmd))
                self.assertTrue(out.strip())

    def test_set_fields_and_values(self):
        rc, out, _ = run("emu:3", "set", "CTRL.CDR_EN=1", "CTRL.CSRC=DAC_B", "DACA=0xA5A", "--verify")
        self.assertEqual(rc, 0)
        self.assertIn("CSRC=DAC_B", out)
        self.assertIn("DACA           0A5A", out)

    def test_set_rejects_bad_input(self):
        with self.assertRaises(SystemExit):
            run("emu:3", "set", "DACA")

    def test_pulse(self):
        rc, out, _ = run("emu:1", "pulse", "TRIG.ARM")
        self.assertEqual((rc, out.strip()), (0, "pulsed RX.TRIG.ARM"))

    def test_raw(self):
        rc, out, _ = run("emu:0", "raw", "W 0D 02", "R 0D", "R 00")
        self.assertEqual(rc, 0)
        self.assertIn("R 0D -> 02", out)
        self.assertIn("R 00 -> 54", out)

    def test_capture(self):
        path = os.path.join(tempfile.mkdtemp(), "cap.txt")
        rc, out, _ = run("emu:1", "capture", "--trig", "IMMEDIATE", "-o", path)
        self.assertEqual(rc, 0)
        with open(path) as f:
            lines = f.read().split()
        self.assertEqual(len([x for x in lines if len(x) == 8 and not x.startswith("#")]), 8192)

    def test_capture_needs_rx(self):
        with self.assertRaises(SystemExit):
            run("emu:3", "capture")

    def test_link_check_json(self):
        rc, out, _ = run("emu:2", "--json", "link-check", "-n", "200")
        self.assertEqual(rc, 0)
        self.assertIn('"errors": 0', out)


if __name__ == "__main__":
    unittest.main()

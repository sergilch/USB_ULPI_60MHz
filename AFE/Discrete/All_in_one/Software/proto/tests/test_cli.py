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

    def test_capture_switches_to_rx(self):
        """S2: capture guides the switch to RX (C4); no source on the line -> timeout, exit 2"""
        rc, out, err = run("emu:3", "--out", tempfile.mkdtemp(), "capture", "--timeout", "0.1",
                           "-o", os.path.join(tempfile.mkdtemp(), "c.txt"))
        self.assertEqual(rc, 2)
        self.assertIn("timeout", err)

    def test_link_check_json(self):
        rc, out, _ = run("emu:2", "--json", "link-check", "-n", "200")
        self.assertEqual(rc, 0)
        self.assertIn('"errors": 0', out)



class CliS2(unittest.TestCase):
    def setUp(self):
        self.out = tempfile.mkdtemp()

    def test_lists(self):
        rc, out, _ = run("functions")
        self.assertEqual(rc, 0)
        for fid in ("T8", "X9", "X-2", "P5", "D9"):
            self.assertIn(fid, out)
        rc, out, _ = run("procedures")
        self.assertIn("board_bringup", out)

    def test_run_function(self):
        rc, out, err = run("emu:2", "--out", self.out, "run", "P5", "step=200", "start=2000")
        self.assertEqual(rc, 0)
        self.assertIn("pll.vco.v480", out)
        self.assertTrue(any(f.startswith("P5_") and f.endswith(".csv") for f in os.listdir(self.out)))
        rc, out, _ = run("emu:0", "--out", self.out, "run", "X-1", "amps=(8,)", "taps=range(5,8)")
        self.assertEqual(rc, 0)
        self.assertIn("best_tap_s = 6", out)

    def test_run_unknown(self):
        with self.assertRaises(SystemExit):
            run("emu", "--out", self.out, "run", "Z9")

    def test_failing_function_exit_code(self):
        rc, out, _ = run("emu:2", "--out", self.out, "run", "P7", "include_ext=False")
        self.assertEqual(rc, 0)
        rc, out, _ = run("emu:2", "--out", self.out, "run", "D5", "max_iter=1", "tol_ppm=1")
        self.assertEqual(rc, 0)                     # no convergence: skipped, not failed
        self.assertIn("skipped", out)

    def test_proc(self):
        rc, out, err = run("emu:2", "--out", self.out, "proc", "pll_bringup")
        self.assertEqual(rc, 0, out + err)
        self.assertIn("PLL bring-up (P10) [EMU]: pass", out)
        self.assertTrue(os.listdir(os.path.join(self.out, "runs")))

    def test_tx_packet(self):
        rc, out, _ = run("none", "tx-packet", "--token", "SETUP", "0", "0")
        self.assertEqual(out.split("  ")[0], "2D 00 10")
        rc, out, _ = run("emu:0", "--out", self.out, "tx-packet", "--data", "DATA1", "0102")
        self.assertIn("CRC16 ok  -> TX user buffer, LEN 5", out)

    def test_decode_offline(self):
        cap = os.path.join(self.out, "c.txt")
        from afebench.emulator import AioBoard
        from afebench.transport import EmulatorTransport
        from afebench.protocol import Link
        from afebench.blocks import TxDriver, RxDriver
        from afebench import rxdecode
        b = AioBoard(sw=0)
        link = Link(EmulatorTransport(b))
        tx = TxDriver(link)
        tx.set(TERM={"HS_TERM_EN": 1})
        tx.start("TEST_PACKET", "HS", rpt=True, gap=256)
        b.set_switches(1)
        link.clock.sleep(0.002)
        words, meta = RxDriver(link).capture(verify=False)
        rxdecode.save(cap, words, dict(tap_m=0, tap_s=7))
        rc, out, _ = run("decode", cap, "--expect", "test_packet")
        self.assertEqual(rc, 0)
        self.assertIn("CRC16 ok", out)
        self.assertIn("expected in order: True", out)

    def test_profile_and_reset_check(self):
        path = os.path.join(self.out, "p.afeprofile")
        self.assertEqual(run("emu", "--out", self.out, "profile", "save", path)[0], 0)
        rc, out, _ = run("emu", "--out", self.out, "profile", "diff", path)
        self.assertIn("CDR: equal", out)
        rc, out, _ = run("emu:3", "--out", self.out, "reset-check", "CDR")
        self.assertIn("CDR: all at reset", out)

    def test_watch_and_log(self):
        log = os.path.join(self.out, "s.log")
        rc, out, _ = run("emu:3", "--out", self.out, "--log", log, "watch", "STATUS", "FCNT", "-n", "3", "--interval", "0.01")
        self.assertEqual(rc, 0)
        self.assertEqual(len(out.strip().splitlines()), 3)
        with open(log) as f:
            self.assertIn("R CDR.FCNT[0]", f.read())
        self.assertTrue(os.path.exists(os.path.join(self.out, "s.transcript.json")))

    def test_preset(self):
        rc, out, _ = run("emu:0", "--out", self.out, "preset", "chirp_k")
        self.assertEqual((rc, out.strip()), (0, "TX preset chirp_k"))


if __name__ == "__main__":
    unittest.main()

"""two boards on a cable (S2b): TX interlock, cable model, Y1-Y9, port roles"""
import json
import os
import tempfile
import unittest

import util  # noqa: F401  (sys.path)

from afebench import bench as bm
from afebench import cable
from afebench.emulator import BoardParams, Cable


def verdicts(r):
    return {v["key"]: v["verdict"] for v in r.verdicts}


class Interlock(unittest.TestCase):
    def test_two_talkers_without_the_interlock(self):
        b, A, B = bm.emulated()
        for s in b.s.values():
            s.driver("TX").before_start = None
        cable._hs_source(b["A"])
        cable._hs_source(b["B"])
        self.assertEqual(len(A.line.collisions), 1)               # the emulator flags it

    def test_interlock_idles_the_other_tx(self):
        b, A, B = bm.emulated()
        A.faults.old_fw = True                                   # guided switches
        cable._hs_source(b["A"])
        self.assertTrue(A.blocks["TX"].model.drives_line(A.blocks["TX"].model.t))
        b["A"].block("RX")                                       # A's switches now on RX
        n0 = len(b["A"].op.log)
        cable._hs_source(b["B"])
        self.assertEqual(A.line.collisions, [])
        self.assertEqual(b.events[-1][1:], ("B", "idled TX of A"))
        mA = A.blocks["TX"].model
        self.assertFalse(mA.drives_line(mA.t))
        self.assertTrue(A.blocks["TX"].regs.f("CTRL", "DRV_DIS"))
        switches = [x for x in b["A"].op.log[n0:] if x[0] == "switch"]
        self.assertIn(("switch", "A", "TX"), switches)            # guided switch of A back to TX

    def test_may_drive_from_the_shadow(self):
        b, A, B = bm.emulated()
        self.assertTrue(b.tx_may_drive("B"))                    # unknown: idled on the first start of A
        cable._hs_source(b["A"])
        self.assertFalse(b.tx_may_drive("B"))
        cable._hs_source(b["B"])
        self.assertFalse(b.tx_may_drive("A"))
        b.all_idle()
        self.assertFalse(b.tx_may_drive("B"))
        # a single shot counts as driving only shortly after its start
        tx = b["A"].block("TX")
        tx.set(CTRL={"DRV_DIS": 0})
        tx.start("TEST_PACKET", "HS", rpt=False)
        self.assertTrue(b.tx_may_drive("A"))
        b["A"].clock.sleep(0.02)
        self.assertFalse(b.tx_may_drive("A"))

    def test_identify_keeps_the_line_idle(self):
        b, A, B = bm.emulated()
        self.assertTrue(b.identify("B"))
        self.assertEqual(A.line.collisions, [])
        self.assertEqual(B.blocks["TX"].model.bursts, 0)          # DRV_DIS = 1: nothing on the line
        self.assertGreater(B.blocks["TX"].model.packets_total(B.blocks["TX"].model.t), 0)


class Tests(unittest.TestCase):
    def test_y1_capture_both_directions(self):
        b, A, B = bm.emulated()
        for tx in ("A", "B"):
            r = cable.hs_capture(b, tx, patterns=("TEST_PACKET", "USER"), taps=range(4, 9), near_end=(tx == "A"))
            self.assertEqual(r.verdict, "pass", r.summary())
            self.assertEqual(r.rows[0][2], r.rows[0][1])          # every decoded packet matches
        self.assertEqual(r.board, "EMU-A (A)")
        self.assertEqual(A.line.collisions, [])

    def test_y2_cdr_and_clock_offset(self):
        b, A, B = bm.emulated()
        r = cable.hs_cdr(b, "A", gaps=(256, 15), duration=0.5)
        self.assertEqual(r.verdict, "pass", r.summary())
        self.assertAlmostEqual(r.derived["clk_rx_ppm"]["mean"], 12.0 - (-25.0), delta=2)
        self.assertAlmostEqual(r.rows[0][4], 1.0, delta=0.01)
        b, A, B = bm.emulated(params_b=BoardParams(seed=2, clk_ppm=-700.0))
        r = cable.hs_cdr(b, "A", gaps=(256,), duration=0.2)
        self.assertEqual(verdicts(r)["usb.hs.rate_ppm"], "fail")

    def test_y3_finds_the_cable_loss(self):
        b, A, B = bm.emulated(cable=Cable(loss_db=3.0))
        r = cable.squelch_far(b, "A")
        self.assertAlmostEqual(r.derived["loss_db"], 3.0, delta=0.25)
        self.assertEqual(b.cable["loss_db"], r.derived["loss_db"])
        self.assertAlmostEqual(r.derived["near_end_ratio"], B.p.sq_ratio, delta=0.002)
        self.assertAlmostEqual(b["B"].cal.get("rx.sq_ratio"), r.derived["near_end_ratio"])   # kept

    def test_y4_matrix_and_a_bad_disconnect_trip(self):
        b, A, B = bm.emulated()
        r = cable.term_matrix(b, "A")
        self.assertEqual(r.verdict, "pass", r.summary())
        both, none = r.rows[0], r.rows[3]
        self.assertEqual((both[0], both[1], both[4] > 0, both[5] > 0), (1, 1, False, False))
        self.assertTrue(none[5] > 0)                               # host-side disconnect detection
        b, A, B = bm.emulated(params_b=BoardParams(seed=2, dc_ratio=0.25))    # trip 302 mV, not 575
        self.assertEqual(verdicts(cable.term_matrix(b, "A"))["cable.term_mismatch"], "fail")

    def test_y5_attach(self):
        b, A, B = bm.emulated()
        r = cable.attach(b, "A")
        self.assertEqual(r.verdict, "pass", r.summary())
        self.assertEqual([row[5] for row in r.rows], ["SE0", "J (FS)", "SE0", "J (LS)", "SE0"])
        self.assertFalse(A.line.dm_pullup)                         # removed again (confirm hook)
        from afebench.session import ScriptOperator
        b2, _, _ = bm.emulated()
        op = ScriptOperator(confirm=False)
        for s in b2.s.values():
            s.op = op
        b2["A"].op.ask_switch = lambda sess, blk: None
        b2.s["A"].link.t.board.set_switches(0)
        b2.s["B"].link.t.board.set_switches(0)
        r2 = cable.attach(b2, "A")
        self.assertEqual(len(r2.rows), 3)                          # LS skipped by the operator
        self.assertIn("LS attach skipped", r2.notes[0])

    def test_y6_fs_and_ls(self):
        b, A, B = bm.emulated()
        for sp in ("FS", "LS"):
            r = cable.fs_packets(b, "B", speed=sp)
            self.assertEqual(r.verdict, "pass", r.summary())
            self.assertGreater(r.derived["matched"], 0)
            self.assertLess(abs(r.derived["rate_ppm"]), 200)

    def test_y6_capture_file_decodes_offline(self):
        from test_cli import run
        out = tempfile.mkdtemp()
        b, A, B = bm.emulated(outdir=out)
        r = cable.fs_packets(b, "A")
        f = r.sub[0].derived["capture_file"]
        rc, o, _ = run("decode", f, "--expect", r.settings["packet"])           # speed from the header
        self.assertEqual(rc, 0, o)
        self.assertIn("FS bit rate from the edges", o)

    def test_y7_chirp(self):
        b, A, B = bm.emulated()
        r = cable.chirp(b, "A")
        self.assertEqual(r.verdict, "pass", r.summary())
        self.assertGreater(r.derived["chirp_k_us"], 60)            # the whole buffer after the trigger
        self.assertEqual(r.rows[1][1], 1)                          # one DC event

    def test_y8_soak(self):
        b, A, B = bm.emulated()
        r = cable.soak(b, "B", duration=30, interval=10)
        self.assertEqual(len(r.rows), 3)
        self.assertEqual(r.verdict, "pass", r.summary())
        self.assertEqual(set(r.derived["clocks"]), {"start", "end"})

    def test_y9_report(self):
        out = tempfile.mkdtemp()
        b, A, B = bm.emulated(outdir=out)
        runs = cable.run_all(b, tests=("Y4", "Y5"), params=cable.QUICK)
        path, text = cable.report(b, runs, out)
        with open(path) as f:
            d = json.load(f)
        self.assertEqual(d["verdict"], "pass")
        self.assertEqual([(t["test"], t["direction"]) for t in d["tests"]],
                         [("Y4", "A->B"), ("Y4", "B->A"), ("Y5", "A->B"), ("Y5", "B->A")])
        self.assertEqual(set(d["boards"]), {"A", "B"})
        self.assertTrue(all(t["file"] and os.path.exists(t["file"]) for t in d["tests"]))
        self.assertIn("Y5", text)


class Ports(unittest.TestCase):
    PORTS = [dict(device="COM7", location="1-1.2"), dict(device="COM9", location="1-1.3")]

    def test_roles_follow_the_location(self):
        path = os.path.join(tempfile.mkdtemp(), "boards.json")
        m = bm.BoardMap(path)
        m.assign("A", "COM7", "1-1.2", "AIO-001")
        m.assign("B", "COM9", "1-1.3", "AIO-002")
        m = bm.BoardMap(path)
        self.assertEqual(m.resolve(self.PORTS), ({"A": "COM7", "B": "COM9"}, []))
        swapped = [dict(device="COM9", location="1-1.2"), dict(device="COM7", location="1-1.3")]
        found, warn = m.resolve(swapped)
        self.assertEqual(found, {"A": "COM9", "B": "COM7"})        # COM numbers swapped (SR13)
        self.assertEqual(len(warn), 2)
        moved = [dict(device="COM7", location="1-4"), dict(device="COM9", location="1-1.3")]
        found, warn = m.resolve(moved)
        self.assertEqual(found["A"], "COM7")
        self.assertIn("adapter moved", warn[0])
        found, warn = m.resolve([self.PORTS[1]])
        self.assertNotIn("A", found)
        self.assertIn("no adapter", warn[0])


class Cli(unittest.TestCase):
    def test_cable_commands(self):
        from test_cli import run
        out = tempfile.mkdtemp()
        rc, o, e = run("emu2", "--out", out, "cable", "Y5", "--tx", "B")
        self.assertEqual(rc, 0, o + e)
        self.assertIn("FS / LS attach and line state, B->A", o)
        rc, o, e = run("emu2", "--out", out, "--cable-name", "USB-C 2 m", "cable", "all", "--tests", "Y4", "Y7")
        self.assertEqual(rc, 0, o + e)
        self.assertIn("cable USB-C 2 m", o)
        self.assertTrue(any(f.startswith("Y9_") for f in os.listdir(out)))
        rc, o, _ = run("emu2", "identify", "A")
        self.assertEqual((rc, o.strip()), (0, "board A (EMU-A): confirmed"))
        with self.assertRaises(SystemExit):
            run("emu", "cable", "Y1")                              # one board: needs --peer

    def test_boards_map(self):
        from test_cli import run
        path = os.path.join(tempfile.mkdtemp(), "b.json")
        rc, o, _ = run("boards", "--map", path)
        self.assertIn("no roles", o)
        rc, o, _ = run("boards", "assign", "A", "COM42", "--serial", "AIO-001", "--map", path)
        self.assertEqual(rc, 0)
        with open(path) as f:
            self.assertEqual(json.load(f)["roles"]["A"]["serial"], "AIO-001")


if __name__ == "__main__":
    unittest.main()

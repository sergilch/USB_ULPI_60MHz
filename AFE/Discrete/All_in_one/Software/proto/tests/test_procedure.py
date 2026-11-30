"""procedures (Q1): step lists valid, runs on good / bad emulated boards, resume; general functions"""
import json
import os
import tempfile
import unittest

from util import emu

from afebench import general, procedure
from afebench.emulator import BoardParams
from afebench.session import EmulatorOperator, ScriptOperator, Session
from afebench.transport import RecordingTransport, EmulatorTransport
from afebench.protocol import Link
from afebench.emulator import AioBoard


def session(params=None, outdir=None):
    board, t, link = emu("TX", params=params) if params else emu("TX")
    return board, Session(link, EmulatorOperator(board), serial="P", outdir=outdir, caldir="")


class StepLists(unittest.TestCase):
    def test_all_load_and_validate(self):
        from afebench import limits
        lim = limits.load()
        ids = procedure.available()
        self.assertEqual(set(ids), {"tx_bringup", "rx_bringup", "pll_bringup", "cdr_bringup", "board_bringup"})
        for pid in ids:
            p = procedure.load(pid, lim)
            self.assertTrue(p["steps"])
        self.assertEqual(len(procedure.load("board_bringup")["steps"]),
                         sum(len(procedure.load(x)["steps"]) for x in ids if x != "board_bringup") + 2)

    def bad(self, text):
        d = tempfile.mkdtemp()
        path = os.path.join(d, "bad.yaml")
        with open(path, "w") as f:
            f.write(text)
        with self.assertRaises(procedure.ProcedureError):
            from afebench import limits
            procedure.load(path, limits.load())

    def test_validation(self):
        self.bad("id: x\ntitle: t\nsteps:\n  - {id: off, title: a}\n")             # YAML boolean id
        self.bad("id: x\ntitle: t\nsteps:\n  - {id: a, colour: red}\n")             # unknown key
        self.bad("id: x\ntitle: t\nsteps:\n  - {id: a, action: no_such}\n")         # unknown action
        self.bad("id: x\ntitle: t\nsteps:\n  - {id: a, measure: [{key: no.such}]}\n")  # unknown limit
        self.bad("id: x\ntitle: t\nsteps:\n  - {id: a}\n  - {id: a}\n")             # duplicate
        self.bad("id: x\ntitle: t\nsteps:\n  - {id: a, kind: sometimes}\n")


class Runs(unittest.TestCase):
    def test_board_bringup_passes_on_a_good_board(self):
        out = tempfile.mkdtemp()
        board, s = session(outdir=out)
        run = procedure.Runner(s).run("board_bringup")
        self.assertEqual(run.verdict, "pass", run.summary())
        with open(run.path) as f:
            d = json.load(f)
        self.assertEqual(len(d["steps"]), len(d["order"]))
        self.assertTrue(any(x.endswith(".csv") for x in os.listdir(out)))

    def test_bad_board_fails_the_right_steps(self):
        board, s = session(BoardParams(pll_t_lock=140e-6, cdr_eye_half=0))
        run = procedure.Runner(s).run("pll_bringup")
        self.assertEqual(run.steps["lock_stats"]["status"], "fail")
        self.assertEqual(run.steps["vco_curve"]["status"], "pass")
        self.assertEqual(run.verdict, "fail")

    def test_manual_readings(self):
        board, t, link = emu("PLL")
        s = Session(link, ScriptOperator({"pll.rail.v5a": 5.0, "pll.spur.ref": -60.0},
                                         on_switch=lambda b: board.set_switches(["TX", "RX", "PLL", "CDR"].index(b))),
                    caldir="", outdir=None)
        run = procedure.Runner(s).run("pll_bringup", only=["power", "noise_spurs"])
        self.assertEqual(run.steps["power"]["values"], {"pll.rail.v5a": 5.0, "pll.rail.vp": None})
        self.assertEqual(run.steps["noise_spurs"]["status"], "fail")            # -60 dBc > -75 dBc

    def test_skip_by_operator(self):
        board, t, link = emu("RX")
        s = Session(link, ScriptOperator(confirm=False, on_switch=lambda b: board.set_switches(
            ["TX", "RX", "PLL", "CDR"].index(b))), caldir="", outdir=None)
        run = procedure.Runner(s).run("rx_bringup", only=["squelch_disc_cal"])
        self.assertEqual(run.steps["squelch_disc_cal"]["status"], "skipped")

    def test_resume_repeats_only_open_steps(self):
        out = tempfile.mkdtemp()
        board, s = session(BoardParams(pll_t_lock=140e-6), outdir=out)
        run1 = procedure.Runner(s).run("pll_bringup")
        self.assertEqual(run1.steps["lock_stats"]["status"], "fail")
        board.p.pll_t_lock = 64e-6                                              # "repaired"
        calls = []
        run2 = procedure.Runner(s).run("pll_bringup", resume=run1.path, progress=lambda st: calls.append(st["id"]))
        self.assertEqual(calls, ["lock_stats"])
        self.assertEqual(run2.verdict, "pass")

    def test_step_error_is_a_failed_step(self):
        board, s = session()
        procedure.ACTIONS["_boom"] = lambda s: 1 / 0
        try:
            e = procedure.Runner(s).step({"id": "x", "action": "_boom"})
        finally:
            del procedure.ACTIONS["_boom"]
        self.assertEqual(e["status"], "fail")
        self.assertIn("ZeroDivisionError", e["note"])


class General(unittest.TestCase):
    def test_profile_cycle_and_integrity(self):
        d = tempfile.mkdtemp()
        board, s = session()
        path = os.path.join(d, "p.afeprofile")
        prof = general.save_profile(s, path=path)
        self.assertEqual(set(prof["blocks"]), {"TX", "RX", "PLL", "CDR"})
        cdr = s.block("CDR")
        cdr.write("DACA", 2700)
        board.faults.random_writes = 4
        s.link.read_id()
        # first, as after a reconnect: the shadow still holds what was written (reads refresh it)
        self.assertTrue(general.integrity_check(s, names=["CDR"])["CDR"])
        diff = general.diff_profile(s, general.load_profile(path))
        self.assertIn(("DACA", 2700, 2600), diff["CDR"])
        general.apply_profile(s, general.load_profile(path))
        self.assertEqual(general.diff_profile(s, prof)["CDR"], [])

    def test_profile_tx_go_last(self):
        board, s = session()
        tx = s.block("TX")
        tx.set(TERM={"HS_TERM_EN": 1})
        tx.start("TEST_PACKET", "HS", rpt=True)
        prof = general.save_profile(s, ["TX"])
        tx.preset("off")
        general.apply_profile(s, prof)
        self.assertTrue(board.blocks["TX"].model.running)

    def test_reset_check(self):
        board, s = session()
        self.assertEqual(general.reset_check(s, ["TX"]), {"TX": []})
        s.block("TX").write("GAP", 7)
        self.assertEqual(general.reset_check(s, ["TX"])["TX"], [("GAP", 7, 256)])

    def test_decode_log(self):
        rec = RecordingTransport(EmulatorTransport(AioBoard(sw=3)))
        link = Link(rec)
        from afebench import regmap
        link.read_regs(regmap.BLOCKS["CDR"], ["DACA"])
        link.write_reg(regmap.BLOCKS["CDR"], "IDLY", 5)
        text = "\n".join(general.decode_log(rec.events))
        self.assertIn("R CDR.DACA[0] -> 28h", text)
        self.assertIn("W CDR.IDLY = 05h", text)


if __name__ == "__main__":
    unittest.main()

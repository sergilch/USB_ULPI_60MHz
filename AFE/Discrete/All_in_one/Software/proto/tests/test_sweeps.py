"""section-3 functions on the emulator: numbers of a good board, verdicts of bad ones"""
import json
import os
import tempfile
import unittest

from util import emu

from afebench import cross, sweeps
from afebench.emulator import BoardParams
from afebench.results import Calibration, Result
from afebench.session import EmulatorOperator, ScriptOperator, Session


def session(block="TX", outdir=None, **params):
    board, t, link = emu(block, params=BoardParams(**params)) if params else emu(block)
    s = Session(link, EmulatorOperator(board), serial="T", outdir=outdir, caldir="")
    return board, s


def verdicts(r):
    return {v["key"]: v["verdict"] for v in r.verdicts}


class Tx(unittest.TestCase):
    def test_presets(self):
        board, s = session()
        for name in ("hs_test_j", "chirp_k", "fs_user", "off"):
            sweeps.tx_preset(s, name)
        m = board.blocks["TX"].model
        self.assertFalse(m.drives_line(m.t))
        sweeps.tx_preset(s, "hs_test_packet")
        self.assertTrue(m.drives_line(m.t))

    def test_dac_override(self):
        board, s = session()
        r = sweeps.tx_dac(s, code=1300)
        self.assertEqual((r.derived["override"], r.derived["dac_code"]), (True, 1300))
        self.assertEqual(board.blocks["TX"].model.dac_code, 1300)
        with self.assertRaises(ValueError):
            sweeps.tx_dac(s, code=200)
        self.assertEqual(sweeps.tx_dac(s, code=200, expert=True).derived["dac_code"], 200)
        r = sweeps.tx_dac(s)
        self.assertEqual((r.derived["override"], r.derived["dac_code"]), (False, 1200))

    def test_v_ctl_table(self):
        board, s = session()
        r = sweeps.tx_amp_steps(s, what="v_ctl", start=False, dwell=0.001)
        self.assertEqual(len(r.rows), 16)
        self.assertEqual(verdicts(r)["tx.bias.v_ctl_table"], "pass")
        s.op.truth["tx.v_ctl"] = lambda: board.blocks["TX"].model.dac_code * 0.5 * 1.03
        self.assertEqual(verdicts(sweeps.tx_amp_steps(s, what="v_ctl", start=False, dwell=0.001))
                         ["tx.bias.v_ctl_table"], "fail")


class Rx(unittest.TestCase):
    def test_squelch_sweep_finds_the_ratio(self):
        board, s = session(sq_ratio=0.091)
        tx = s.block("TX")
        tx.set(TERM={"HS_TERM_EN": 1})
        tx.start("TEST_PACKET", "HS", rpt=True, gap=256)
        tx.dac_override(187)                                    # about 125 mV
        r = sweeps.squelch_sweep(s, 1000, 1800, 10, dwell=0.005)
        self.assertAlmostEqual(r.derived["ratio"], 0.091, delta=0.001)
        self.assertEqual(r.derived["code_for_125_mV"], round(125 / r.derived["ratio"]))
        self.assertAlmostEqual(s.cal.get("rx.sq_ratio"), r.derived["ratio"])
        self.assertEqual(s.block("RX").get("DAC_SQ"), 1320)    # restored (apply = False)

    def test_sweep_without_source(self):
        board, s = session("RX")
        r = sweeps.squelch_sweep(s, 1000, 1100, 50, dwell=0.005, amplitude_mV=125)
        self.assertIn("no events", r.notes[0])
        self.assertEqual(r.verdicts[0]["verdict"], "skipped")

    def test_disc_trip_fails_on_a_bad_board(self):
        board, s = session(dc_ratio=0.56)                      # trip 678 mV at the reset code
        cross._tx_running(s)
        r = sweeps.disc_sweep(s, 1000, 1800, 20, dwell=0.005)
        self.assertEqual(verdicts(r)["rx.disc.trip"], "fail")

    def test_capture_x4(self):
        out = tempfile.mkdtemp()
        board, s = session(outdir=out)
        cross._tx_running(s)
        r = sweeps.rx_capture_decode(s)
        self.assertEqual(r.verdict, "pass")
        self.assertGreater(r.derived["matched"], 10)
        self.assertTrue(os.path.exists(r.derived["capture_file"]))

    def test_tap_sweep(self):
        board, s = session(rx_skew_ps=200.0)                   # best TAP_S - TAP_M = 4
        cross._tx_running(s)
        r = sweeps.rx_tap_sweep(s, taps=range(0, 10))
        self.assertEqual(r.derived["best_tap_s"], 4)
        self.assertEqual(s.block("RX").get("TAP_S"), 4)


class Pll(unittest.TestCase):
    def test_vco_curve(self):
        board, s = session("PLL")
        ctrl0 = s.block("PLL").get("CTRL")
        r = sweeps.pll_vco_curve(s, 2000, 4500, 100)
        self.assertAlmostEqual(r.derived["v480_V"], 3.2, delta=0.02)
        self.assertAlmostEqual(r.derived["kvco_MHz_per_V"], 20, delta=0.5)
        self.assertEqual(s.block("PLL").get("CTRL"), ctrl0)    # closed loop again
        board2, s2 = session("PLL", pll_v480=3.9)
        self.assertEqual(verdicts(sweeps.pll_vco_curve(s2, 2000, 4500, 100))["pll.vco.v480"], "fail")

    def test_lock_stats(self):
        board, s = session("PLL")
        self.assertEqual(sweeps.pll_lock_stats(s, 5).verdict, "pass")
        board, s = session("PLL", pll_t_lock=130e-6)
        r = sweeps.pll_lock_stats(s, 5)
        self.assertEqual(r.verdict, "fail")
        self.assertEqual(r.derived["t_lock"]["max"], 130)

    def test_reference_cases(self):
        board, s = session("PLL")
        r = sweeps.pll_reference_cases(s)
        self.assertEqual(r.verdict, "pass")
        self.assertEqual([row[0] for row in r.rows], ["24M", "19M2", "26M", "26M_REAL26"])
        self.assertEqual(r.rows[2][4:6], [0, 1])               # 26 MHz: no lock, refsel_err
        s2 = Session(s.link, ScriptOperator(confirm=False), caldir="", outdir=None)
        r2 = sweeps.pll_reference_cases(s2)
        self.assertEqual(len(r2.rows), 2)                      # no external reference: skipped

    def test_phase_and_stability(self):
        board, s = session("PLL")
        self.assertEqual(sweeps.pll_phase_stats(s, 8).derived["valid"], 8)
        r = sweeps.pll_stability(s, duration=5, interval=0.5)
        self.assertEqual(len(r.rows), 10)
        self.assertAlmostEqual(r.derived["f_offset_ppm"], 0, delta=1)


class Cdr(unittest.TestCase):
    def test_calibration(self):
        board, s = session("CDR", cdr_offset_ppm=-1500.0)
        r = sweeps.cdr_freq_cal(s)
        self.assertEqual(r.verdict, "pass")
        self.assertLess(abs(r.derived["ppm"]), 200)
        self.assertEqual(s.cal.get("cdr.va_480_mV"), r.derived["va_mV"])

    def test_calibration_out_of_range(self):
        board, s = session("CDR", cdr_offset_ppm=100000.0)     # 48 MHz: V_A 2.6 + 2.4 V > 4.095 V
        r = sweeps.cdr_freq_cal(s)
        self.assertEqual(r.verdicts[0]["verdict"], "skipped")
        self.assertTrue(r.notes)
        self.assertEqual(s.block("CDR").get("DACA"), 2600)     # restored

    def test_tuning_curves(self):
        board, s = session("CDR")
        r = sweeps.cdr_tuning_curve(s, "coarse", 2000, 4000, 200)
        self.assertEqual(r.columns, ["coarse_mV", "f_Hz", "cdr_ch_out_V"])   # cdr_host.py CSV format
        self.assertAlmostEqual(r.derived["slope_MHz_per_V"], 14, delta=0.3)
        r = sweeps.cdr_tuning_curve(s, "va", 2000, 3200, 200)
        self.assertAlmostEqual(r.derived["slope_MHz_per_V"], -20, delta=0.3)

    def test_packets_ber_bathtub(self):
        board, s = session("CDR")
        r = sweeps.cdr_packet_test(s, duration=0.05)
        self.assertEqual(r.verdict, "pass")
        self.assertEqual(sweeps.cdr_ber(s, 60).verdict, "pass")
        r = sweeps.cdr_bathtub(s, dwell=0.02)
        self.assertEqual(r.derived["centre_tap"], 19)
        self.assertEqual(s.block("CDR").get("IDLY"), 19)

    def test_unlocked_packets_fail(self):
        board, s = session("CDR", cdr_pull_ppm=100.0)          # the 350 ppm offset is outside the pull range
        r = sweeps.cdr_packet_test(s, duration=0.05, detune_pct=(0,))
        self.assertEqual(verdicts(r)["cdr.packets.missing"], "fail")


class Cross(unittest.TestCase):
    def test_x1_x2_x3_x4(self):
        self.assertEqual(self._cross(False), 0)                # FW-1: nobody at the switches
        self.assertGreater(self._cross(True), 10)

    def _cross(self, old_fw):
        board, s = session()
        board.faults.old_fw = old_fw
        r = cross.loopback(s, amps=(0, 15), taps=range(4, 9))
        self.assertEqual((r.verdict, r.derived["best_tap_s"]), ("pass", 6))
        r = cross.squelch_matrix(s, dwell=0.005)
        self.assertEqual(r.verdict, "pass")
        self.assertAlmostEqual(r.derived["sq_ratio"], board.p.sq_ratio, delta=0.002)
        r = cross.tx_rx_cdr(s, 0.2)
        self.assertAlmostEqual(r.derived["rx_ratio"], 1.0, delta=0.01)
        r = cross.pll_cdr(s)
        self.assertEqual(r.verdict, "pass")
        self.assertAlmostEqual(r.derived["tracking_MHz_per_V"], 14 * board.p.pll_replica_gain, delta=0.5)
        return len([x for x in s.op.log if x[0] == "switch"])

    def test_guided_switch_times_out(self):
        board, t, link = emu("TX")
        board.faults.old_fw = True
        s = Session(link, ScriptOperator(), caldir="", outdir=None, switch_timeout=0.5)
        from afebench.protocol import BlockMismatch
        with self.assertRaises(BlockMismatch):
            s.block("CDR")


class Results(unittest.TestCase):
    def test_save_and_calibration(self):
        out = tempfile.mkdtemp()
        r = Result("P5", "x", columns=["a", "b"])
        r.add(1, 2.5)
        r.judge("pll.vco.v480", 3.0)
        path = r.save(out)
        with open(path) as f:
            d = json.load(f)
        self.assertEqual((d["verdict"], d["rows"]), ("pass", [[1, 2.5]]))
        with open(path[:-5] + ".csv") as f:
            self.assertEqual(f.read().splitlines(), ["a,b", "1,2.5"])
        c = Calibration.for_board(out, "B1")
        c.set("rx.sq_ratio", 0.094, "X9")
        self.assertEqual(Calibration.for_board(out, "B1").get("rx.sq_ratio"), 0.094)
        with self.assertRaises(ValueError):
            r.add(1)


if __name__ == "__main__":
    unittest.main()

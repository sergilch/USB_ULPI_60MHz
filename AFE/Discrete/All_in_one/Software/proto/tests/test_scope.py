"""afebench.scope: synthetic waveforms of known parameters, SPICE parity, import, mask, CLI"""
import contextlib
import io
import json
import os
import tempfile
import unittest

from util import PROTO, emu

try:
    import numpy as np
    from afebench.scope import draw, driver, fsls, hs, runs, study, synth, waveform
    from afebench.scope.waveform import Waveform, WaveformError
except ImportError:
    raise unittest.SkipTest("no numpy")
import afebench_cli
from afebench import bench, rxdecode, usb
from afebench.session import Cancelled, EmulatorOperator, ScriptOperator, Session

SIM = os.path.normpath(os.path.join(PROTO, "..", "..", "..", "Transmitter", "sim", "results"))


def verdicts(r):
    return {v["key"]: v["verdict"] for v in r.verdicts}


class Import(unittest.TestCase):
    def load(self, text, **kw):
        with tempfile.TemporaryDirectory() as d:
            p = os.path.join(d, "w.csv")
            with open(p, "w", encoding="utf-8") as f:
                f.write(text)
            return waveform.load_csv(p, **kw)

    def test_headers_and_separators(self):
        rows = [(1e-10 * k, 0.1 * (k % 3), -0.1 * (k % 5)) for k in range(40)]
        tek = "Model,MDO34\nSample Interval,1e-10\nRecord Length,40\n\nTIME,CH1,CH3\n" + "".join(
            "%.6e,%.4f,%.4f\n" % r for r in rows)
        w = self.load(tek)
        self.assertEqual(list(w.ch), ["CH1", "CH3"])
        self.assertEqual(len(w), 40)
        self.assertAlmostEqual(w.dt * 1e10, 1.0, places=6)
        self.assertAlmostEqual(w.ch["CH3"][4], -0.4)
        plain = self.load("".join("%.6e,%.4f,%.4f\n" % r for r in rows))
        self.assertEqual(list(plain.ch), ["CH1", "CH2"])
        comma = self.load("t;a;b\n" + "".join(("%.6e;%.4f;%.4f\n" % r).replace(".", ",") for r in rows))
        np.testing.assert_allclose(comma.ch["b"], w.ch["CH3"])

    def test_bad_files(self):
        good = ["%d,%d\n" % (k, k % 2) for k in range(30)]
        for text in ("", "hello\n", "".join(good[:20] + ["abc,1\n"] + good[20:]), "".join(good[:10] + good[20:]),
                     "".join(good[:20] + ["20,1,5\n"])):
            with self.assertRaises(WaveformError):
                self.load(text)

    def test_round_trip(self):
        w = synth.hs(dt=100e-12)
        with tempfile.TemporaryDirectory() as d:
            p = os.path.join(d, "w.csv")
            waveform.save_csv(p, w)
            v = waveform.load_csv(p)
        np.testing.assert_allclose(v.ch["DP"], w.ch["DP"], atol=1e-6)
        self.assertAlmostEqual(v.dt / w.dt, 1, places=9)

    def test_upsample(self):
        t = np.arange(400) * 0.2e-9
        f = 1e9                                     # 5 samples per period
        y = waveform.upsample(0.3 + np.sin(2 * np.pi * f * t), 8)
        x = 0.2e-9 / 8 * np.arange(len(y))
        s = slice(200, -200)
        np.testing.assert_allclose(y[s], 0.3 + np.sin(2 * np.pi * f * x[s]), atol=2e-3)


class HighSpeed(unittest.TestCase):
    def test_known_parameters(self):
        for tr, amp, ppm, jit in ((600e-12, 0.4, 100, 40e-12), (520e-12, 0.37, -300, 0), (800e-12, 0.43, 0, 80e-12)):
            r, pks = hs.analyse([synth.hs(t_edge=tr, amp=amp, ppm=ppm, jitter=jit, count=3, cm=0.02)], bandwidth=4e9)
            m = hs.measure(pks)
            self.assertEqual(len(pks), 3)
            self.assertEqual([p.decode() for p in pks], [(usb.TEST_PACKET, "CRC16 ok")] * 3)
            self.assertAlmostEqual(m["v_j"], amp, delta=2e-3)
            self.assertAlmostEqual(m["v_k"], -amp, delta=2e-3)
            self.assertAlmostEqual(m["rise"] * 1e12, tr * 1e12, delta=6)
            self.assertAlmostEqual(m["fall"] * 1e12, tr * 1e12, delta=6)
            # slow jitter leaks a little into the fitted rate of a 1 us packet
            self.assertAlmostEqual(m["rate_ppm"], ppm, delta=1 + 0.3 * jit * 1e12)
            # the line fit changes the injected sine a little (160 -> 169 ps): same fit here
            b = usb.line_bits(usb.TEST_PACKET, hs=True)
            k = np.array([i for i in range(1, len(b)) if b[i] != b[i - 1]])
            j = 1e12 * jit * np.sin(2 * np.pi * k / 37.3)
            self.assertAlmostEqual(m["jitter_pp"] * 1e12, np.ptp(j - np.polyval(np.polyfit(k, j, 1), k)), delta=6)
            self.assertAlmostEqual(m["eop_bits"], 8, delta=0.1)
            self.assertAlmostEqual(m["v_cross_cm"], amp / 2 + 0.02, delta=2e-3)
            self.assertEqual(r.verdict, "pass")

    def test_verdicts_of_bad_signals(self):
        self.assertEqual(verdicts(hs.analyse([synth.hs(t_edge=400e-12)])[0])["usb.hs.thsr"], "fail")
        self.assertEqual(verdicts(hs.analyse([synth.hs(ppm=900)])[0])["usb.hs.rate_ppm"], "fail")
        self.assertEqual(verdicts(hs.analyse([synth.hs(amp=0.25)])[0])["usb.hs.mask_hits"], "fail")
        r = hs.analyse([synth.hs(amp=0.54)])[0]      # over the 525 mV line, outside the hexagon
        self.assertEqual((verdicts(r)["usb.hs.mask_hits"], r.derived["mask_bits_hit"]), ("fail", 0))
        self.assertGreater(r.derived["mask_peak_hits"], 0)
        self.assertIn(hs.PEAK_NOTE, r.notes)
        self.assertEqual(verdicts(hs.analyse([synth.hs(jitter=300e-12)])[0])["usb.hs.mask_hits"], "fail")

    def test_no_packet_fails(self):
        rng = np.random.default_rng(1)
        n = Waveform(0, 1e-10, {"a": rng.normal(0, 0.01, 5000), "b": rng.normal(0, 0.01, 5000)})
        r, pks = hs.analyse([n])
        self.assertEqual((pks, r.verdict), ([], "fail"))

    def test_idle_noise_and_differential_probe(self):
        w = synth.scope(synth.hs(count=2, t_edge=600e-12), 20e9, 100e-12, noise=8e-3)
        self.assertEqual(len(hs.packets(w)), 2)
        d = Waveform(w.t0, w.dt, {"CH1": w.ch["DP"] - w.ch["DM"]})
        pks = hs.packets(d)
        self.assertEqual([p.decode()[1] for p in pks], ["CRC16 ok"] * 2)
        self.assertIsNone(hs.measure(pks)["v_cross_cm"])

    def test_gauge(self):
        hexagon = hs.masks()["1"]["hexagon"]
        g = hs.gauge([0.5, 0.5, 0.5, 0.075, 0.925, 0.375, 0.5], [0, 0.3, -0.6, 0, 0, 0.3, 0.15], hexagon)
        np.testing.assert_allclose(g, [0, 1, 2, 1, 1, 1, 0.5], atol=1e-9)
        for m in hs.masks().values():                # symmetric about the centre, convex
            p = np.array(m["hexagon"]) - [0.5, 0]
            np.testing.assert_allclose(p, -np.roll(p, 3, axis=0), atol=1e-12)
            np.testing.assert_allclose(hs.gauge(p[:, 0] + 0.5, p[:, 1] * 1e-3, m["hexagon"]), 1, atol=1e-9)

    def test_notes(self):
        w = synth.hs()
        self.assertTrue(any("not confirmed" in n for n in hs.analyse([w], 4)[0].notes))
        self.assertFalse(any("not confirmed" in n for n in hs.analyse([w], 1)[0].notes))
        self.assertTrue(any("indicative" in n for n in hs.analyse([w], 1, bandwidth=1e9)[0].notes))
        self.assertEqual(hs.analyse([w], 1, bandwidth=2.5e9)[0].notes, [])

    def test_load_and_skew(self):
        self.assertAlmostEqual(hs.load_factor(50), 0.95)
        self.assertAlmostEqual(hs.load_factor(45), 1.0)
        w = synth.hs(amp=0.4 / 0.95)
        self.assertAlmostEqual(hs.analyse([w], load_ohm=50)[0].derived["v_j_mV"], 400, delta=2)
        w = synth.hs()
        late = Waveform(0, w.dt, {"DP": w.ch["DP"], "DM": np.interp(w.t - 100e-12, w.t, w.ch["DM"])})
        np.testing.assert_allclose(late.deskewed("DM", 100e-12).ch["DM"][:-20], w.ch["DM"][:-20], atol=1e-6)

    def test_svg(self):
        s = draw.eye_svg(hs.packets(synth.hs()), 1, "a < b")
        import xml.etree.ElementTree as ET
        self.assertTrue(ET.fromstring(s).tag.endswith("svg"))


class FullLowSpeed(unittest.TestCase):
    def test_known_parameters(self):
        for speed, tr, tf, dt, ppm in (("FS", 10e-9, 11e-9, 0.4e-9, 500), ("FS", 6e-9, 6e-9, 1e-9, 0),
                                       ("LS", 140e-9, 120e-9, 2e-9, -3000)):
            m = fsls.measure(synth.fsls(speed=speed, tr=tr, tf=tf, dt=dt, ppm=ppm), speed)
            self.assertAlmostEqual(m["tr"] / tr, 1, delta=0.03)
            self.assertAlmostEqual(m["tf"] / tf, 1, delta=0.03)
            self.assertAlmostEqual(m["voh"], 3.2, delta=0.02)
            self.assertAlmostEqual(m["rate_ppm"], ppm, delta=30)
            self.assertAlmostEqual(m["se0"] / (2 * fsls.TB[speed]), 1, delta=0.03)
            self.assertEqual(m["packets"], 1)

    def test_crossover(self):
        # rising wire first: the wires cross above the middle; linear edges of tr / 0.8
        w = synth.fsls(tr=10e-9, tf=10e-9, skew=2e-9, dt=0.1e-9)
        want = 1.65 + 1e-9 * 3.1 / (10e-9 / 0.8)
        for v in fsls.measure(w, "FS")["vcrs"]:
            self.assertAlmostEqual(v, want, delta=0.02)
        r = fsls.analyse(synth.fsls(skew=6e-9), "FS")
        self.assertEqual(verdicts(r)["usb.fsls.vcrs"], "fail")

    def test_verdicts(self):
        self.assertEqual(fsls.analyse(synth.fsls(), "FS").verdict, "pass")
        self.assertEqual(verdicts(fsls.analyse(synth.fsls(tr=24e-9, tf=24e-9), "FS"))["usb.fs.tfr"], "fail")
        self.assertEqual(fsls.analyse(Waveform(0, 1e-9, {"a": np.zeros(9999), "b": np.zeros(9999)}), "FS").verdict, "fail")


class Spice(unittest.TestCase):
    """same numbers as the evaluation in Transmitter/sim (its wave.txt files are not committed)"""

    def path(self, name):
        p = os.path.join(SIM, name, "wave.txt")
        if not os.path.exists(p):
            self.skipTest("no " + p)
        return p

    def test_hs_eye(self):
        p = self.path("eye_BFT92")
        with open(os.path.join(SIM, "summary.json")) as f:
            ref = json.load(f)["eye_BFT92"]
        for end, nodes in (("near", ("np", "nm")), ("far", ("fp", "fm"))):
            r, pks = hs.analyse([waveform.load_spice(p, *nodes)], bandwidth=4e9)
            m, e = hs.measure(pks), ref[end]
            self.assertEqual(pks[0].decode(), (usb.TEST_PACKET, "CRC16 ok"))
            self.assertAlmostEqual(1e3 * m["v_j"], e["vJ_mV"], delta=2)
            self.assertAlmostEqual(1e3 * m["eye_height"], e["eye_height_mV"], delta=15)
            self.assertAlmostEqual(1e12 * m["rise"], e["rise_ps"], delta=5)
            self.assertAlmostEqual(1e12 * m["jitter_pp"], e["jitter_pp_ps"], delta=5)
            self.assertEqual(r.verdict, "pass")

    def test_fsls(self):
        with open(os.path.join(SIM, "fsls_summary.json")) as f:
            ref = json.load(f)
        for name, speed in (("fs_nom", "FS"), ("ls_600p", "LS")):
            m = fsls.measure(waveform.load_spice(self.path("fsls_" + name), "lp", "lm", dt=100e-12), speed)
            e = ref[name]
            self.assertEqual(m["edges"], e["n_edges"])
            self.assertAlmostEqual(1e9 * m["tr"] / e["tr_ns"][1], 1, delta=0.03)
            # the script's single low level (0 V) makes its FS fall times 4 % longer (fsls.py)
            self.assertAlmostEqual(1e9 * m["tf"] / e["tf_ns"][1], 1, delta=0.05)
            for a, b in zip(m["vcrs"], e["vcrs_V"]):
                self.assertAlmostEqual(a, b, delta=0.01)
            self.assertAlmostEqual(1e9 * m["se0"] / e["eop_se0_ns"], 1, delta=0.01)


class Study(unittest.TestCase):
    def test_rise_time_error_grows(self):
        r, eyes = study.run(synth.hs(t_edge=595e-12), "synthetic", acquisitions=2)
        rise = dict(zip(r.column("scope"), r.column("rise_ps")))
        self.assertEqual(set(eyes), set(study.SCOPES))
        self.assertAlmostEqual(rise["ideal"], 595, delta=5)
        self.assertAlmostEqual(rise["DSO9254A"], 612, delta=12)          # root sum of squares
        self.assertLess(rise["DSO9254A"], rise["DPO7104"])
        self.assertLess(rise["DPO7104"], rise["MDO34 1 GHz"] + 5)
        self.assertLess(rise["MDO34 1 GHz"], rise["MDO34 500 MHz"])

    def test_slow_scope_hides_fast_edges(self):
        # THSR is a minimum: a 400 ps edge (violation) must be seen as one
        w = synth.hs(t_edge=400e-12)
        def rise(s):
            _, rate, tr = study.SCOPES[s]
            return verdicts(hs.analyse([synth.scope(w, rate, tr, noise=2e-3)])[0])["usb.hs.thsr"]
        self.assertEqual((rise("DSO9254A"), rise("MDO34 1 GHz")), ("fail", "pass"))


def session():
    board, _, link = emu("TX")
    return board, Session(link, EmulatorOperator(board), serial="T", outdir=None, caldir="")


class Runs(unittest.TestCase):
    def check_restored(self, board, before):
        m = board.blocks["TX"].model
        self.assertFalse(m.drives_line(m.t))
        self.assertEqual(self.regs(board), before)

    @staticmethod
    def regs(board):
        g = board.blocks["TX"].regs.get
        return {k: g(k) for k in ("TERM", "TRIM_TX", "TRIM_LEAD", "DAC")}

    def test_eye(self):
        board, s = session()
        before = self.regs(board)
        r, pks = runs.eye(s, driver.SimScope(board), acquisitions=2)
        self.assertEqual((r.verdict, len(pks)), ("pass", 4))
        # 17.78 mA into 45 || 50 ohm, corrected to 45 || 45
        self.assertAlmostEqual(r.derived["v_j_mV"], 400, delta=4)
        self.check_restored(board, before)

    def test_amp_sweep(self):
        board, s = session()
        s.block("TX").set_amp(3)
        before = self.regs(board)
        r = runs.amp_sweep(s, driver.SimScope(board), amps=(0, 4, 8, 12, 15), acquisitions=1)
        self.assertEqual(r.derived["best_tx_amp"], 8)
        self.assertAlmostEqual(r.derived["amp_mV_per_code"], 17.78 / 1200 * 22.5, delta=0.005)
        self.assertAlmostEqual(s.cal.get("tx.amp_mV_per_code"), r.derived["amp_mV_per_code"])
        self.assertEqual(r.verdict, "pass")
        self.check_restored(board, before)

    def test_lead_lag(self):
        board, s = session()
        before = self.regs(board)
        r = runs.lead_lag_sweep(s, driver.SimScope(board), leads=(0, 5, 31), lags=(0, 4))
        for le, la, lead, eop in (row[:4] for row in r.rows):
            self.assertAlmostEqual(lead, le, delta=0.15)
            self.assertAlmostEqual(eop, 8 + la, delta=0.15)
        self.assertEqual(r.verdict, "pass")
        self.check_restored(board, before)

    def test_term_sweep(self):
        b, _, _ = bench.emulated(outdir=None, caldir="")
        board = b["A"].link.t.board
        r = runs.term_sweep(b, driver.SimScope(board, load_ohm=None), acquisitions=1)
        level = {tuple(row[:2]): row[2] for row in r.rows}
        self.assertAlmostEqual(level[1, 1], 400, delta=4)
        self.assertAlmostEqual(level[1, 0], 800, delta=8)
        self.assertEqual(r.verdict, "pass")
        self.assertFalse(board.line.collisions)
        with self.assertRaises(ValueError):
            runs.term_sweep(b, driver.SimScope(board))

    def test_fsls_run(self):
        for speed in ("FS", "LS"):
            board, s = session()
            before = self.regs(board)
            self.assertEqual(runs.fsls_run(s, driver.SimScope(board), speed).verdict, "pass")
            self.check_restored(board, before)

    def test_restored_after_an_error(self):
        board, s = session()
        before = self.regs(board)
        with self.assertRaises(WaveformError):
            runs.amp_sweep(s, driver.FileScope([]), amps=(0, 1))
        self.check_restored(board, before)

    def test_folder_scope(self):
        with tempfile.TemporaryDirectory() as d:
            waveform.save_csv(os.path.join(d, "old.csv"), synth.fsls())

            class Op(ScriptOperator):
                answer = True

                def confirm(self, text):
                    if self.answer:
                        waveform.save_csv(os.path.join(d, "new.csv"), synth.hs(dt=50e-12))
                    return self.answer
            op = Op()
            sc = driver.FolderScope(d, op)
            self.assertEqual(len(hs.packets(sc.acquire())), 1)
            op.answer = False
            with self.assertRaises(Cancelled):
                sc.acquire()
            op.confirm = lambda text: True
            with self.assertRaises(WaveformError):           # confirmed, but nothing saved
                sc.acquire()

    def test_compare(self):
        a, b = hs.packets(synth.hs(t_edge=600e-12)), hs.packets(synth.hs(t_edge=700e-12, amp=0.38))
        r = runs.compare([("A", a), ("B", b), ("empty", [])], digital=rxdecode.digital_eye([0] * 64, {}))
        d = r.derived["delta B"]
        self.assertAlmostEqual(d["v_j_mV"], -20, delta=2)
        self.assertAlmostEqual(d["rise_ps"], 100, delta=8)
        self.assertEqual([row[0] for row in r.rows], ["A", "B", "empty", "digital eye (X12)"])
        self.assertIn("<svg", draw.eye_svg(a, second=b))


class Cli(unittest.TestCase):
    def run_cli(self, *argv):
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            rc = afebench_cli.main(list(argv))
        return rc, out.getvalue()

    def test_hs_and_fsls(self):
        with tempfile.TemporaryDirectory() as d:
            a, b, svg = (os.path.join(d, x) for x in ("hs.csv", "fs.csv", "eye.svg"))
            waveform.save_csv(a, synth.hs(dt=50e-12))
            waveform.save_csv(b, synth.fsls())
            rc, out = self.run_cli("scope", "hs", a, "--bw", "2.5e9", "--svg", svg, "--out", d)
            self.assertEqual(rc, 0, out)
            self.assertTrue(os.path.exists(svg))
            self.assertIn("CRC16 ok", out)
            self.assertTrue([x for x in os.listdir(d) if x.startswith("E5") and x.endswith(".json")])
            rc, out = self.run_cli("scope", "compare", a, a, "--svg", svg)
            self.assertEqual(rc, 0, out)
            with contextlib.redirect_stderr(io.StringIO()):
                rc, out = self.run_cli("emu", "--out", d, "scope-run", "eye", "-n", "1", "--svg", svg)
            self.assertEqual(rc, 0, out)
            rc, out = self.run_cli("scope", "fsls", b, "--json")
            self.assertEqual((rc, json.loads(out)["verdict"]), (0, "pass"))
            with self.assertRaises(SystemExit):
                self.run_cli("scope", "hs", os.path.join(d, "missing.csv"))


if __name__ == "__main__":
    unittest.main()

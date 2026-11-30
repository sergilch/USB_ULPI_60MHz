"""emulator: conformance with the RTL-checked register behaviour, select rule, models"""
import os
import unittest

from util import REGMAP_DIR, emu

from afebench.emulator import SETTLE_S, AioBoard
from afebench.emulator.regfile import RegFile
from afebench import regmap

try:
    import regmap_lib
    import check_regmap
    HAVE_PROBE = True
except ImportError:                         # PyYAML missing
    HAVE_PROBE = False


@unittest.skipUnless(HAVE_PROBE, "regmap tools need PyYAML")
class Conformance(unittest.TestCase):
    """the emulator must pass the operation list that check_regmap.py runs against
    the real controllers (ro values from models / signatures and the dump excluded)"""

    def run_block(self, name):
        rm = regmap_lib.load()
        b = rm.blocks[name]
        rtl = os.path.normpath(os.path.join(REGMAP_DIR, b.rtl["file"]))
        if not os.path.exists(rtl):
            self.skipTest("RTL not found")
        p = check_regmap.Probe(b, REGMAP_DIR)
        p.build_ops()
        board, t, _ = emu(name)
        regs = board.blocks[name].regs
        errs = []
        for kind, args, exp in p.ops:
            if kind == "R":
                e, care, what = exp
                r, _k = b.at(args[0])
                if r is not None and r.access == "ro" and r.const is None:
                    care = 0
                t.write(bytes([0x52, args[0]]))
                got = t.read(1, 0.001)
                if not got:
                    errs.append("R %02X: no reply" % args[0])
                elif (got[0] ^ e) & care:
                    errs.append("R %02X %s: %02X, expected %02X" % (args[0], what, got[0], e))
            elif kind == "W":
                act, what = exp
                before = dict(regs.events)
                t.write(bytes([0x57, args[0], args[1]]))
                t.clock.sleep(1e-4)
                for s, want in (act or {}).items():
                    fired = regs.events.get(s, 0) > before.get(s, 0)
                    if want is True and not fired:
                        errs.append("W %s: no %s" % (what, s))
                    if want is False and fired:
                        errs.append("W %s: unexpected %s" % (what, s))
        self.assertEqual(errs, [], name)

    def test_tx(self):
        self.run_block("TX")

    def test_rx(self):
        self.run_block("RX")

    def test_pll(self):
        self.run_block("PLL")

    def test_cdr(self):
        self.run_block("CDR")


class Uart(unittest.TestCase):
    def test_select_needs_quiet_lines(self):
        board, t, link = emu("CDR")
        board.set_switches(2)
        for _ in range(20):                         # traffic every 0.5 ms: never quiet long enough
            self.assertEqual(link.read_id(), 0x43)
            t.clock.sleep(0.0005)
        t.clock.sleep(SETTLE_S * 1.05)
        self.assertEqual(link.read_id(), 0x50)

    def test_bytes_ignored_during_dump(self):
        board, t, _ = emu("RX")
        t.write(bytes([0x44, 0, 0, 16, 0]) + b"\x57\x05\x1F")   # write during the dump: lost
        self.assertEqual(len(t.read(64, 0.1)), 64)
        t.write(b"\x52\x05")
        self.assertEqual(t.read(1, 0.1), b"\x00")                # TAP_M still 0
        self.assertEqual(board.blocks["RX"].regs.ignored_bytes, 3)

    def test_reply_dropped_while_transmitting(self):
        rf = RegFile(regmap.BLOCKS["CDR"])
        bt = rf.bt
        self.assertEqual(len(rf.rx_byte(0x52, 0.0) + rf.rx_byte(0x00, bt)), 1)
        # a second request completing within the first reply's byte time: dropped (tx_go pulse)
        rf.rx_byte(0x52, bt * 1.2)
        self.assertEqual(rf.rx_byte(0x00, bt * 1.5), [])
        self.assertEqual(rf.dropped_replies, 1)

    def test_shared_latch(self):
        """why multi-byte reads must not be interleaved: one hold register per block"""
        board, t, link = emu("CDR")
        m = board.blocks["CDR"].model
        m.txpkt, m.rxpkt = 0x010203, 0x0A0B0C
        t.write(b"\x52\x10\x52\x13\x52\x11")          # TXPKT low, RXPKT low, TXPKT mid
        got = t.read(3, 0.1)
        self.assertEqual(got[2], 0x0B)                  # RXPKT's byte, not TXPKT's

    def test_floating_rxd_noise(self):
        board, t, link = emu("CDR")
        before = dict(board.blocks["CDR"].regs.store)
        board.faults.random_writes = 5
        link.read_id()
        self.assertNotEqual(before, board.blocks["CDR"].regs.store)


class Models(unittest.TestCase):
    def test_pll_reference_cases(self):
        from afebench.blocks import PllDriver
        board, t, link = emu("PLL")
        p = PllDriver(link)
        t.clock.sleep(0.01)
        self.assertEqual(p.get("FCNT"), 40960)
        p.set_refsel("REF_19M2")
        p.set(CTRL={"REFSRC": "OSC_19M2"})
        t.clock.sleep(0.01)
        self.assertEqual(p.get("FCNT"), 51200)
        p.set(CTRL={"REFSRC": "SMA"})
        p.set_refsel("REF_26M")
        t.clock.sleep(0.01)
        st = p.status()
        self.assertEqual((st["PLL_LOCK"], st["REFSEL_ERR"]), (0, 1))
        self.assertTrue(505e6 <= p.f_bit() <= 512e6)
        p.set_refsel("REF_26M", real26=True)
        t.clock.sleep(0.01)
        self.assertEqual(p.status()["PLL_LOCK"], 1)
        self.assertEqual(p.read("R_DIV", "N_DIV", "CPI"), {"R_DIV": 13, "N_DIV": 120, "CPI": 7})

    def test_pll_open_loop_curve(self):
        from afebench.blocks import PllDriver
        board, t, link = emu("PLL")
        p = PllDriver(link)
        f = []
        for mv in (2700, 3200, 3700):
            p.set_open_loop(True, dac_mv=mv)
            t.clock.sleep(0.003)
            f.append(p.f_bit())
        self.assertAlmostEqual(f[1], 480e6, delta=0.1e6)
        self.assertAlmostEqual((f[2] - f[0]) / 1.0, 20e6, delta=0.2e6)   # Kvco

    def test_tx_packets_and_line_amplitude(self):
        board, t, link = emu("TX")
        from afebench.blocks import TxDriver
        tx = TxDriver(link)
        tx.set(TERM={"HS_TERM_EN": 1})
        tx.start("TEST_PACKET", "HS", rpt=True, gap=256)
        n0, t0 = tx.get("PKT_CNT"), t.clock.now()
        t.clock.sleep(0.001)
        n1, t1 = tx.get("PKT_CNT"), t.clock.now()
        cyc = board.blocks["TX"].model.cycle_time()
        self.assertAlmostEqual((n1 - n0) & 0xFF, ((t1 - t0) / cyc) % 256, delta=2)
        self.assertAlmostEqual(board.line.hs_amplitude_mv(), 800, delta=1)   # one 45-ohm end
        board.p.host_load = True
        self.assertAlmostEqual(board.line.hs_amplitude_mv(), 400, delta=1)   # both ends

    def test_tx_buffer(self):
        board, t, link = emu("TX")
        from afebench.blocks import TxDriver
        TxDriver(link).load_buffer(bytes(range(0x80, 0x90)))
        self.assertEqual(bytes(board.blocks["TX"].model.buf[:16]), bytes(range(0x80, 0x90)))
        self.assertEqual(link.read_reg(regmap.BLOCKS["TX"], "BUF_ADDR"), 16)


if __name__ == "__main__":
    unittest.main()

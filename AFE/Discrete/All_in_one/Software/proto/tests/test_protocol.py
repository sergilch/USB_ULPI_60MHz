"""protocol rules 4.2.1-4.2.6 under fault injection"""
import unittest

from util import Tap, emu

from afebench import regmap
from afebench.protocol import BlockMismatch, Link, LinkError, LinkTimeout, VerifyError
from afebench.transport import RecordingTransport

CDR, RX, TX, PLL = (regmap.BLOCKS[n] for n in ("CDR", "RX", "TX", "PLL"))


class Batching(unittest.TestCase):
    def test_one_write_per_batch_with_guards(self):
        board, t, _ = emu("CDR")
        rec = RecordingTransport(t)
        link = Link(rec)
        vals = link.read_regs(CDR, ["STATUS", "FCNT", "PERR"])
        writes = [e for e in rec.events if e[0] == "w"]
        self.assertEqual(len(writes), 1)
        frame = bytes.fromhex(writes[0][1])
        addrs = list(frame[1::2])
        self.assertEqual(addrs, [0x00, 0x0A, 0x0D, 0x0E, 0x0F, 0x22, 0x23, 0x24, 0x25, 0x00])  # low first
        self.assertEqual(set(vals), {"STATUS", "FCNT", "PERR"})

    def test_large_batch_is_split(self):
        board, t, link = emu("CDR")
        got = link.read_bytes(CDR, [0x00] * 600)
        self.assertEqual(got, b"C" * 600)
        self.assertEqual(link.stats["batches"], 3)

    def test_tx_alias_guard(self):
        board, t, link = emu("TX")
        with self.assertRaises(ValueError):
            link.read_bytes(TX, [0x1D])

    def test_multibyte_value_consistent(self):
        board, t, link = emu("CDR")
        m = board.blocks["CDR"].model
        m.pbits = 0x12345678
        self.assertEqual(link.read_reg(CDR, "PBITS"), 0x12345678)


class Guard(unittest.TestCase):
    def test_switch_change_is_reported(self):
        board, t, link = emu("CDR")
        link.read_regs(CDR, ["STATUS"])
        board.set_switches(2)
        t.clock.sleep(0.002)
        with self.assertRaises(BlockMismatch) as cm:
            link.read_regs(CDR, ["STATUS"])
        self.assertEqual(cm.exception.got, 0x50)

    def test_garbage_is_retried(self):
        board, t, link = emu("CDR")
        board.faults.garbage = [0xAA]
        v = link.read_regs(CDR, ["CTRL"])
        self.assertEqual(v["CTRL"], 0x04)
        self.assertEqual(link.stats["retries"], 1)
        self.assertEqual(link.stats["resyncs"], 1)

    def test_lost_reply_is_retried(self):
        board, t, link = emu("CDR")
        board.faults.drop_replies = 1
        self.assertEqual(link.read_regs(CDR, ["CTRL"])["CTRL"], 0x04)
        self.assertEqual(link.stats["timeouts"], 1)

    def test_dead_link_raises(self):
        board, t, link = emu("CDR")
        board.faults.mute_until = 10.0
        with self.assertRaises(LinkTimeout):
            link.read_regs(CDR, ["CTRL"])


class Writes(unittest.TestCase):
    def test_low_byte_first_and_one_transfer(self):
        board, t, _ = emu("CDR")
        tap = Tap(t)
        link = Link(tap)
        link.write_reg(CDR, "DACA", 0xA5A)
        self.assertEqual(tap.writes[0], bytes([0x57, 0x06, 0x5A, 0x57, 0x07, 0x0A]))
        self.assertEqual(board.blocks["CDR"].regs.events.get("dac_cs_n"), 1)   # one commit, on the high byte

    def test_verify(self):
        board, t, _ = emu("CDR")
        link = Link(Tap(t, on_write=lambda d: d[:-1] + bytes([d[-1] ^ 1]) if d[0] == 0x57 else d))
        with self.assertRaises(VerifyError):
            link.write_reg(CDR, "TXGAP", 10, verify=True)
        link2 = Link(t)
        link2.write_reg(CDR, "TXLEN", 0, verify=True)       # zero_reads_as: 0 reads back as 1

    def test_ro_rejected(self):
        board, t, link = emu("CDR")
        with self.assertRaises(ValueError):
            link.write_reg(CDR, "STATUS", 1)

    def test_pulse_leaves_stored_bits(self):
        board, t, link = emu("CDR")
        link.write_fields(CDR, "CTRL", CDR_EN=1, CSRC="DAC_B")
        m = board.blocks["CDR"].model
        m.txpkt = 1234
        link.pulse(CDR, "CTRL", "CLR")
        self.assertEqual(m.txpkt, 0)
        self.assertEqual(link.read_reg(CDR, "CTRL"), 0x15)
        with self.assertRaises(ValueError):
            link.write_fields(CDR, "CTRL", CLR=1)

    def test_rmw_never_writes_pulse_bits(self):
        board, t, _ = emu("PLL")
        tap = Tap(t)
        link = Link(tap)
        link.write_fields(PLL, "CTRL", LED=1)
        data = [w for w in tap.writes if w[0] == 0x57][0]
        self.assertEqual(data[2] & 0x20, 0)                  # LOL_CLR not written


class Dump(unittest.TestCase):
    def ref(self, n, verify=False):
        board, t, link = emu("RX")
        board.blocks["RX"].model._trigger()
        return board, t, link, link.dump(0, n, verify=verify)

    def test_chunked(self):
        board, t, link, words = self.ref(3000)
        self.assertEqual(len(words), 3000)
        self.assertEqual(board.dump_count, 3)
        m = board.blocks["RX"].model
        self.assertEqual(words, [m.dump_word(i) for i in range(3000)])

    def test_lost_byte_rereads_the_chunk(self):
        board, t, link = emu("RX")
        board.blocks["RX"].model._trigger()
        board.faults.dump_drop_at = 100
        words = link.dump(0, 2048)
        m = board.blocks["RX"].model
        self.assertEqual(words, [m.dump_word(i) for i in range(2048)])
        self.assertEqual(link.stats["dump_rereads"], 1)

    def test_verified_dump_catches_a_flipped_bit(self):
        for old in (False, True):                             # DUMP_CRC / every chunk read twice
            board, t, _ = emu("RX")
            board.faults.old_fw = old
            board.blocks["RX"].model._trigger()
            state = {"n": 0}

            def flip(got):
                if len(got) > 10:
                    state["n"] += 1
                    if state["n"] == 1:                       # the first chunk read: one bad bit
                        got = got[:5] + bytes([got[5] ^ 0x10]) + got[6:]
                return got
            link = Link(Tap(t, on_read=flip))
            words = link.dump(0, 512, verify=True)
            m = board.blocks["RX"].model
            self.assertEqual(words, [m.dump_word(i) for i in range(512)])
            self.assertEqual(state["n"], 3 if old else 2)
            self.assertGreaterEqual(link.stats["dump_rereads"], 1)

    def test_dump_needs_rx(self):
        board, t, link = emu("CDR")
        with self.assertRaises(BlockMismatch):
            link.dump(0, 4)


class Misc(unittest.TestCase):
    def test_link_check(self):
        board, t, link = emu("PLL")
        r = link.link_check(500)
        self.assertEqual((r["block"], r["errors"], r["reads"]), ("PLL", 0, 500))

    def test_identify_after_garbage(self):
        board, t, link = emu("RX")
        board.faults.garbage = [0x00, 0x13]
        self.assertEqual(link.identify().name, "RX")

    def test_link_error_type(self):
        self.assertTrue(issubclass(BlockMismatch, LinkError))


class Firmware(unittest.TestCase):
    """FW-1 block select, FW-3 command timeout, FW-7 dump CRC"""

    def test_select_every_block(self):
        board, t, link = emu("TX")
        for b in (CDR, RX, PLL, TX, PLL):
            self.assertTrue(link.select(b))
            self.assertEqual(link.identify().name, b.name)
        t.clock.sleep(0.1)
        self.assertEqual(link.identify().name, "PLL")         # lasts
        link.select_release()
        t.clock.sleep(0.002)
        self.assertEqual(link.identify().name, "TX")
        link.select(PLL)
        board.set_switches(1)
        t.clock.sleep(0.002)
        self.assertEqual(link.identify().name, "RX")          # moved switches win

    def test_session_needs_no_operator(self):
        from afebench.session import Session, ScriptOperator
        for old in (False, True):
            board, t, link = emu("TX")
            board.faults.old_fw = old
            asked = []
            op = ScriptOperator(on_switch=lambda b: (asked.append(b), board.set_switches(regmap.BLOCKS[b].sw)))
            s = Session(link, op, caldir="", outdir=None)
            self.assertEqual(s.block("CDR").NAME, "CDR")
            self.assertEqual(asked, ["CDR"] if old else [])

    def test_cut_write_is_dropped(self):
        for old, want in ((False, 0x07), (True, 0x12)):       # 52h & 1Fh: the next R byte was written
            board, t, link = emu("RX")
            board.faults.old_fw = old
            t.write(bytes([0x57, 0x06]))
            link.resync()
            self.assertEqual(link.read_reg(RX, "TAP_S"), want)

    def test_dump_crc_reads_once(self):
        for old, dumps in ((False, 2), (True, 4)):
            board, t, link = emu("RX")
            board.faults.old_fw = old
            board.blocks["RX"].model._trigger()
            words = link.dump(0, 2048, verify=True)
            self.assertEqual(words, [board.blocks["RX"].model.dump_word(i) for i in range(2048)])
            self.assertEqual(board.dump_count, dumps)


if __name__ == "__main__":
    unittest.main()

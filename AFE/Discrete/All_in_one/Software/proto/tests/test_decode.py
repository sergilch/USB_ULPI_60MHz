"""usb.py packet helpers and rxdecode.py (X5 / X7 / X12) incl. parity with Receiver/host/rx_decode.py"""
import importlib.util
import os
import random
import unittest

from util import PROTO, emu

from afebench import rxdecode, usb
from afebench.blocks import RxDriver, TxDriver
from afebench.emulator import BoardParams

REF = os.path.normpath(os.path.join(PROTO, "..", "..", "..", "Receiver", "host", "rx_decode.py"))


def reference():
    spec = importlib.util.spec_from_file_location("rx_decode_ref", REF)
    m = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(m)
    return m


def capture(pattern="TEST_PACKET", tap_s=None, params=None, length=None, gap=256, user=None):
    board, t, link = emu("TX", params=params) if params else emu("TX")
    tx = TxDriver(link)
    tx.set(TERM={"HS_TERM_EN": 1})
    if user is not None:
        tx.load_buffer(user)
    tx.start(pattern, "HS", rpt=True, gap=gap, length=length)
    board.set_switches(1)
    t.clock.sleep(0.002)
    rx = RxDriver(link)
    if tap_s is not None:
        rx.write("TAP_S", tap_s)
    return rx.capture(pre=64, verify=False)


class Packets(unittest.TestCase):
    def test_known_values(self):
        self.assertEqual(usb.token("SETUP", 0, 0), bytes([0x2D, 0x00, 0x10]))   # USB 2.0 example
        self.assertEqual(usb.check(usb.TEST_PACKET), "CRC16 ok")                # tx_seq.v ROM
        self.assertEqual(len(usb.TEST_PACKET), 56)
        self.assertEqual(usb.check(usb.data("DATA1", b"")), "CRC16 ok")
        self.assertEqual(usb.data("DATA0", b"")[1:], b"\x00\x00")               # CRC16 of nothing

    def test_crc5_against_reference(self):
        ref = reference() if os.path.exists(REF) else None
        rng = random.Random(3)
        for _ in range(300):
            a, e = rng.randrange(128), rng.randrange(16)
            tk = usb.token("IN", a, e)
            self.assertTrue(usb.crc5_ok(tk[1], tk[2]))
            if ref:
                self.assertTrue(ref.crc5_ok(tk[1], tk[2]))
                self.assertFalse(ref.crc5_ok(tk[1] ^ 1, tk[2]))

    def test_prbs7_packet_matches_tx_seq(self):
        p = usb.prbs7_packet(32)
        self.assertEqual(p[0], 0xC3)
        self.assertEqual(len(p), 35)
        self.assertEqual(usb.check(p), "CRC16 ok")
        # tx_seq.v prbs7_byte from seed 7Fh, stepped by hand: o[i] = x[6], x = {x[5:0], x[6]^x[5]}
        # byte 0: 1111111 0 (LSB first) = 7Fh; byte 1: 0000 0100 = 20h
        self.assertEqual(usb.prbs7_tx(2), bytes([0x7F, 0x20]))

    def test_line_coding_roundtrip(self):
        for pkt in (usb.TEST_PACKET, usb.sof(0x7FF), usb.prbs7_packet(40), usb.data("DATA1", b"\xff" * 20)):
            bits = [1] * 20 + usb.line_bits(pkt) + [1] * 20
            data, st = rxdecode.decode_line(bits)
            self.assertEqual((bytes(data), st), (pkt, "ok"))

    def test_stuffing(self):
        bits = usb.line_bits(b"\xff", hs=False)
        self.assertEqual(len(bits), 8 + 8 + 1)          # FS SYNC, 8 ones + one stuffed zero


class Decoder(unittest.TestCase):
    def test_capture_decodes(self):
        words, meta = capture()
        res = rxdecode.analyse(words, meta)
        self.assertGreaterEqual(len(res), 10)
        self.assertTrue(all(r["status"] == "CRC16 ok" for r in res))
        c = rxdecode.compare(res, [usb.TEST_PACKET])
        self.assertTrue(c["in_order"])
        self.assertEqual(c["bit_errors"], 0)
        for r in res:
            self.assertAlmostEqual(r["t_on_ns"], 11, delta=1.5)
            self.assertAlmostEqual(r["t_off_ns"], 20, delta=1.5)

    def test_user_and_prbs_packets(self):
        pkt = usb.data("DATA1", bytes(range(20)))
        words, meta = capture("USER", user=pkt, length=len(pkt))
        c = rxdecode.compare(rxdecode.analyse(words, meta), [pkt])
        self.assertGreater(c["found"], 5)
        words, meta = capture("PRBS7", length=48)
        c = rxdecode.compare(rxdecode.analyse(words, meta), [usb.prbs7_packet(48)])
        self.assertGreater(c["found"], 5)

    def test_compare_counts_bit_errors(self):
        words, meta = capture()
        res = rxdecode.analyse(words, meta)
        wrong = bytearray(usb.TEST_PACKET)
        wrong[20] ^= 0x05
        c = rxdecode.compare(res, [bytes(wrong)])
        self.assertEqual(c["found"], 0)
        self.assertEqual(c["bit_errors"], 2 * len(res))

    @unittest.skipUnless(os.path.exists(REF), "Receiver/host/rx_decode.py not found")
    def test_parity_with_reference_script(self):
        ref = reference()
        for tap_s, jit in ((7, 60.0), (6, 120.0), (2, 60.0)):
            words, meta = capture(tap_s=tap_s, params=BoardParams(rx_jitter_ps=jit))
            meta = {k: str(v) for k, v in meta.items()}
            self.assertEqual(rxdecode.analyse(words, meta), ref.analyse(words, meta), "TAP_S %d" % tap_s)

    def test_interleave_estimates_the_skew(self):
        for skew in (0.0, 60.0, 200.0):
            words, meta = capture(tap_s=6, params=BoardParams(rx_skew_ps=skew))
            il = rxdecode.interleave(words, meta)
            self.assertAlmostEqual(il["skew_ps"], 6 * 78.125 + skew, delta=40)
            self.assertAlmostEqual(il["tap_s_estimate"], (520.8 - skew) / 78.125, delta=0.6)

    def test_digital_eye(self):
        words, meta = capture()
        e = rxdecode.digital_eye(words, meta)
        self.assertGreater(e["edges"], 1000)
        self.assertEqual(sum(e["hist"]), e["edges"])
        self.assertLess(abs(e["mean_ui"]), 0.05)

    def test_file_roundtrip(self):
        import tempfile
        words, meta = capture()
        path = os.path.join(tempfile.mkdtemp(), "c.txt")
        rxdecode.save(path, words, dict(tap_m=0, tap_s=7, pre=64))
        w2, m2 = rxdecode.load(path)
        self.assertEqual((w2, m2["tap_s"]), (words, "7"))


if __name__ == "__main__":
    unittest.main()

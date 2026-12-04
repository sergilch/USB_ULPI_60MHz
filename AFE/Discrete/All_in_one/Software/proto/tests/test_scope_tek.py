"""afebench.scope.tek / vxi11 against a simulated TDS7404 behind a small VXI-11 server"""
import socketserver
import struct
import threading
import unittest

from util import emu

try:
    import numpy as np
    from afebench.scope import driver, runs, tek, vxi11
    from afebench.scope.waveform import WaveformError
except ImportError:
    raise unittest.SkipTest("no numpy")
from afebench.session import EmulatorOperator, Session


class Instrument:
    """the part of the TDS7404 the driver uses; signal from driver.SimScope"""

    def __init__(self, sim=None, idn="TEKTRONIX,TDS7404,B010101,CF:91.1CT FV:2.0.0", probe="", ohm=50.0, rate=None, max_offset=5.0,
                 diff=None):
        """probe: one name for all channels or {channel: name}; diff: channel that sees D+ - D-"""
        self.sim, self.idn, self.probe, self.ohm, self.rate = sim, idn, probe, ohm, rate
        self.max_offset, self.diff = max_offset, diff
        self.v, self.log, self.wf, self.running = {}, [], None, 0

    def num(self, k):
        return float(self.v[k.upper()])

    def write(self, text):
        """-> answer bytes or None"""
        self.log.append(text)
        u = text.upper()
        if not u.split()[0].endswith("?"):
            k, _, val = u.partition(" ")
            self.v[k] = val
            if (k, val) == ("ACQUIRE:STATE", "RUN"):
                try:
                    self.wf, self.running = self.sim.acquire(), 0
                except WaveformError:
                    self.running = 1                # no trigger: stays armed
            return None
        k = u[:-1]
        if k == "CURVE":
            return self.curve()
        ans = {"*IDN": self.idn, "*OPC": "1", "ACQUIRE:STATE": self.running}
        if k in ans:
            return ("%s\n" % ans[k]).encode()
        if k.endswith("PROBE:ID:TYPE"):
            p = self.probe.get(int(k[2]), "") if isinstance(self.probe, dict) else self.probe
            return ('"%s"\n' % p).encode()
        if k.endswith("PROBE:RESISTANCE"):
            return b"%g\n" % self.ohm
        if k.endswith(":OFFSET"):
            return b"%g\n" % self.offset(k[:3])
        if k == "HORIZONTAL:RECORDLENGTH":
            return b"%d\n" % self.num(k)
        if k == "HORIZONTAL:MAIN:SAMPLERATE":
            return b"%g\n" % (self.rate or self.num("HORizontal:RECOrdlength") / (10 * self.num("HORizontal:MAIn:SCAle")))
        src = self.v["DATA:SOURCE"]
        return b"%.9e\n" % {"YMULT": self.num(src + ":SCAle") / 25, "YOFF": 25 * self.num(src + ":POSition"), "YZERO": self.offset(src),
                            "XINCR": self.wf.dt, "XZERO": 0, "PT_OFF": 100}[k.split(":")[1]]

    def offset(self, ch):
        return min(self.max_offset, self.num(ch + ":OFFSet"))

    def curve(self):
        src = self.v["DATA:SOURCE"]
        w = list(self.wf.ch.values())
        if self.diff is not None and src == "CH%d" % self.diff:
            y = w[0] - w[1]
        else:
            y = w[0 if src == self.v["TRIGGER:A:EDGE:SOURCE"] else 1]
        raw = np.round((y - self.offset(src)) / (self.num(src + ":SCAle") / 25) + 25 * self.num(src + ":POSition"))
        b = np.clip(raw, -128, 127).astype(np.int8).tobytes()
        n = str(len(b))
        return ("#%d%s" % (len(n), n)).encode() + b + b"\n"


class Server(socketserver.ThreadingTCPServer):
    """VXI-11 core channel; reads in pieces of 5000 bytes, replies in two RPC fragments"""
    allow_reuse_address = daemon_threads = True

    def __init__(self, inst):
        self.inst, self.out, self.links = inst, b"", 0
        super().__init__(("127.0.0.1", 0), Handler)
        threading.Thread(target=self.serve_forever, kwargs={"poll_interval": 0.02}, daemon=True).start()


class Handler(socketserver.StreamRequestHandler):
    def handle(self):
        while True:
            h = self.rfile.read(4)
            if len(h) < 4:
                return
            m = self.rfile.read(struct.unpack(">I", h)[0] & 0x7FFFFFFF)
            xid, proc, a = struct.unpack(">I", m[:4])[0], struct.unpack(">I", m[20:24])[0], m[40:]
            r = struct.pack(">6I", xid, 1, 0, 0, 0, 0) + self.reply(proc, a)
            for part, last in ((r[:10], 0), (r[10:], 0x80000000)):
                self.wfile.write(struct.pack(">I", last | len(part)) + part)

    def reply(self, proc, a):
        s = self.server
        if proc == vxi11.CREATE_LINK:
            s.links += 1
            n, = struct.unpack(">I", a[12:16])
            return struct.pack(">4I", 0 if a[16:16 + n] == b"inst0" else 3, 7, 0, 1024)
        if proc == vxi11.DEVICE_WRITE:
            n, = struct.unpack(">I", a[16:20])
            s.out = s.inst.write(a[20:20 + n].decode().strip()) or b""
            return struct.pack(">2I", 0, n)
        if proc == vxi11.DEVICE_READ:
            if not s.out:
                return struct.pack(">3I", 15, 0, 0)
            part, s.out = s.out[:5000], s.out[5000:]
            return struct.pack(">2I", 0, 0 if s.out else vxi11.REASON_END) + vxi11.opaque(part)
        s.links -= 1
        return struct.pack(">I", 0)


class Tek(unittest.TestCase):
    def start(self, load=50.0, **kw):
        board, _, link = emu("TX")
        s = Session(link, EmulatorOperator(board), serial="T", outdir=None, caldir="")
        srv = Server(Instrument(driver.SimScope(board, 4e9, 10e9, 100e-12, load_ohm=load), **kw))
        self.addCleanup(srv.server_close)
        self.addCleanup(srv.shutdown)
        return s, srv

    def connect(self, srv, **kw):
        sc = tek.connect("127.0.0.1", port=srv.server_address[1], sleep=lambda t: None, **kw)
        self.addCleanup(sc.close)
        return sc

    def test_hs_eye(self):
        s, srv = self.start()
        sc = self.connect(srv, channels=(3, 1), bandwidth=4e9, load_ohm=50.0)
        r, pks = runs.eye(s, sc, acquisitions=2)
        self.assertEqual((r.verdict, len(pks)), ("pass", 4))
        self.assertAlmostEqual(r.derived["v_j_mV"], 400, delta=5)
        self.assertEqual(r.settings["scope"], "Tektronix TDS7404")
        log = srv.inst.log
        self.assertIn("ACQuire:SAMPlingmode RT", log)
        self.assertIn("SELect:CH2 OFF", log)
        self.assertLess(log.index("SELect:CH3 ON"), log.index("SELect:CH2 OFF"))
        sc.close()
        self.assertEqual(srv.links, 0)

    def test_fs_ls_high_impedance(self):
        for sp in ("FS", "LS"):
            s, srv = self.start(None, probe="TCA-1MEG", ohm=1e6)
            sc = self.connect(srv, bandwidth=4e9)
            self.assertEqual(sc.bandwidth, 500e6)
            self.assertEqual(runs.fsls_run(s, sc, sp).verdict, "pass")

    def test_hs_differential_probe(self):
        """P7350 on CH3 for HS, 2 x P6243 (TCA-BNC) on CH1 / CH2 for FS / LS"""
        s, srv = self.start(None, probe={1: "P6243", 2: "P6243", 3: "P7350"}, ohm=1e6, diff=3)
        sc = self.connect(srv, bandwidth=4e9, diff=3)
        r, pks = runs.eye(s, sc, acquisitions=2)
        self.assertEqual(len(pks), 4)
        self.assertEqual({row[-1] for row in r.rows}, {"CRC16 ok"})    # every packet decoded
        self.assertAlmostEqual(r.derived["v_j_mV"], 800, delta=15)     # one board: open line, no far-end 45 ohm
        self.assertIsNone(r.derived["v_cross_cm_mV"])
        self.assertEqual(sc.bandwidth, 4e9)
        self.assertEqual(r.settings["diff_channel"], 3)
        log = srv.inst.log
        for x in ("SELect:CH3 ON", "SELect:CH1 OFF", "SELect:CH2 OFF", "TRIGger:A:EDGE:SOUrce CH3", "CH3:OFFSet 0"):
            self.assertIn(x, log)
        del log[:]
        self.assertEqual(runs.fsls_run(s, sc, "FS").verdict, "pass")
        self.assertEqual(sc.bandwidth, 1e9)                 # P6243
        self.assertIn("SELect:CH3 OFF", log)
        self.assertIn("TRIGger:A:EDGE:SOUrce CH1", log)
        sc.setup("HS")
        self.assertEqual(sc.bandwidth, 4e9)

    def test_hs_single_ended_p6243(self):
        s, srv = self.start(None, probe="P6243", ohm=1e6)
        sc = self.connect(srv, bandwidth=4e9)
        r, _ = runs.eye(s, sc, acquisitions=1)
        self.assertEqual(sc.bandwidth, 1e9)
        self.assertTrue(any("indicative" in n for n in r.notes))

    def test_offset_not_taken(self):
        s, srv = self.start(None, probe="P7240", ohm=20e3, max_offset=1.0)
        sc = self.connect(srv)
        sc.setup("HS")
        with self.assertRaisesRegex(WaveformError, "offset"):
            sc.setup("FS")

    def test_fs_refused_on_50_ohm(self):
        for load in (50.0, None):                       # told so, or reported by the scope
            s, srv = self.start(load)
            sc = self.connect(srv, load_ohm=load)
            with self.assertRaisesRegex(WaveformError, "high-impedance"):
                runs.fsls_run(s, sc, "FS")
            self.assertNotIn("ACQuire:STATE RUN", srv.inst.log)

    def test_errors(self):
        s, srv = self.start()
        sc = self.connect(srv, trigger_timeout=0.2)
        with self.assertRaises(WaveformError):
            sc.acquire()                                # no setup
        sc.setup("HS")
        with self.assertRaisesRegex(WaveformError, "no trigger"):
            sc.acquire()                                # TX is off
        self.assertEqual(srv.inst.log[-1], "ACQuire:STATE OFF")
        srv.inst.rate = 2.5e9
        with self.assertRaisesRegex(WaveformError, "MS/s"):
            sc.setup("HS")
        srv.inst.idn = "KEYSIGHT,DSO9254A,1,1"
        with self.assertRaisesRegex(WaveformError, "not a TDS7000"):
            self.connect(srv)
        with self.assertRaisesRegex(WaveformError, "not accessible"):
            self.connect(srv, device="inst9")
        for kw in (dict(channels=(1, 1)), dict(diff=2), dict(diff=5), dict(diff=3, load_ohm=50.0)):
            with self.assertRaises(ValueError):
                self.connect(srv, **kw)

    def test_clipping(self):
        s, srv = self.start()
        sc = self.connect(srv)
        sc.setup("HS")
        srv.inst.v["CH1:SCALE"] = "0.02"
        s.block("TX").preset("hs_test_packet")
        with self.assertRaisesRegex(WaveformError, "clipped"):
            sc.acquire()

    def test_block(self):
        self.assertEqual(tek.block(b"#13abc\n"), b"abc")
        for b in (b"", b"abc", b"#", b"#15abc", b"#10"):
            with self.assertRaises(WaveformError):
                tek.block(b)


if __name__ == "__main__":
    unittest.main()

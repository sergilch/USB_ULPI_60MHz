"""afebench.scope.driver - where waveforms come from (plan section 4, IScope)

    IScope       identify, setup, acquire, close
    FileScope    plays back a list of files, one per acquire()
    FolderScope  any scope without a driver: the operator triggers it and saves a CSV into
                 a folder; the newest new file is taken
    SimScope     the emulated board's line through synth.scope() (tests, demo)

Live drivers (E2): tek.TekTDS (TDS7404 over VXI-11).
"""
import glob
import os

from .. import usb
from ..session import Cancelled
from . import synth, waveform


class IScope:
    name = "scope"
    bandwidth = None            # Hz, scope and probe together
    load_ohm = None             # input resistance per wire when the scope is the far-end load

    def setup(self, kind):
        """kind: 'HS', 'FS', 'LS': channels, timebase, trigger"""

    def acquire(self):
        """one acquisition -> Waveform with D+ and D- as the first two channels"""
        raise NotImplementedError

    def settings(self):
        return dict(scope=self.name, bandwidth_Hz=self.bandwidth, load_ohm=self.load_ohm)

    def close(self):
        pass


class FileScope(IScope):
    name = "files"

    def __init__(self, files, bandwidth=None, load_ohm=None):
        self.files, self.bandwidth, self.load_ohm = list(files), bandwidth, load_ohm

    def acquire(self):
        if not self.files:
            raise waveform.WaveformError("no waveform file left for this acquisition")
        return waveform.load_csv(self.files.pop(0))


class FolderScope(IScope):
    name = "operator + folder"

    def __init__(self, folder, operator, bandwidth=None, load_ohm=None, pattern="*.csv"):
        self.folder, self.op, self.pattern = folder, operator, pattern
        self.bandwidth, self.load_ohm = bandwidth, load_ohm
        self.kind = "HS"
        self.seen = set(self._files())

    def _files(self):
        return {(p, os.path.getmtime(p), os.path.getsize(p)) for p in glob.glob(os.path.join(self.folder, self.pattern))}

    def setup(self, kind):
        self.kind = kind

    def acquire(self):
        self.seen |= self._files()
        if not self.op.confirm("Scope: acquire %s packets, save D+ and D- as CSV into %s" % (self.kind, self.folder)):
            raise Cancelled("scope acquisition skipped")
        new = self._files() - self.seen
        if not new:
            raise waveform.WaveformError("no new file in %s" % self.folder)
        self.seen |= new
        return waveform.load_csv(max(new, key=lambda x: x[1])[0])


class SimScope(IScope):
    """emulated board -> what a scope at its connector records.  load_ohm: the scope inputs
    are the far-end load (fixture; the emulated line has no such load, so it is added here),
    None: a high-impedance differential probe on the line as it is.  t_edge, ppm, jitter:
    the HS driver's true values (the emulator has no waveform of its own)"""

    def __init__(self, board, bandwidth=2.5e9, rate=20e9, rise=142e-12, load_ohm=50.0, t_edge=595e-12, ppm=0.0,
                 jitter=10e-12, noise=2e-3):
        self.board, self.bandwidth, self.rate, self.rise, self.load_ohm = board, bandwidth, rate, rise, load_ohm
        self.t_edge, self.ppm, self.jitter, self.noise = t_edge, ppm, jitter, noise
        self.n = 0
        self.name = "simulated %.3g GHz, %.3g GS/s" % (bandwidth / 1e9, rate / 1e9)

    def _level(self, talker):
        if self.load_ohm is None:
            return self.board.line.amplitude_mv(self.board, talker) * 1e-3
        g = 1 / self.load_ohm
        for b in self.board.line.boards:
            g += (1 / 45.0 if b.blocks["TX"].regs.f("TERM", "HS_TERM_EN") else 0) + (1 / 45.0 if b.p.host_load else 0)
        return min(1.0, talker.blocks["TX"].model.hs_current_ma() * 1e-3 / g)

    def acquire(self):
        self.n += 1
        drv = self.board.line.drivers(self.board.now())
        if not drv:
            raise waveform.WaveformError("scope: no trigger (nobody drives the line)")
        regs = drv[0].blocks["TX"].regs
        tx = drv[0].blocks["TX"].model
        pkt = usb.tx_packet(regs.f("PATTERN", "PATTERN"), regs.get("LEN"), bytes(tx.buf))
        if pkt is None:
            raise waveform.WaveformError("scope: the TX pattern is no packet")
        sp = tx.speed()
        if sp == 0:
            a = self._level(drv[0])
            wf = synth.hs(pkt, amp=a, t_edge=self.t_edge, ppm=self.ppm, jitter=self.jitter, count=2,
                          lead=regs.f("TRIM_LEAD", "TX_LEAD"), lag=regs.f("TRIM_LEAD", "TX_LAG"),
                          sync=not regs.f("CTRL", "SYNC_DIS"))
            return synth.scope(wf, self.rate, self.rise, self.noise, full_scale=max(1.2, 2.5 * a), jitter=1.5e-12,
                               phase=(0.37 * self.n) % 1, seed=self.n)
        ls = sp == 2
        wf = synth.fsls(pkt, "LS" if ls else "FS", *((137e-9, 126e-9) if ls else (11.5e-9, 11.3e-9)))
        return synth.scope(wf, 1e9, self.rise, 5e-3, full_scale=10.0, seed=self.n)

"""afebench.scope.tek - live driver (E2) for the Tektronix TDS7404 (TDS7000 series)

Commands: "CSA7000 Series, TDS7000 Series Online Programmer Manual".  LAN: VXI-11 server of
the scope (menu Utilities > LAN Server Status: on).  Not yet run on the instrument.

D+ and D- on two channels (default CH1, CH2); with diff=<channel> HS is taken from that
channel alone (differential probe, D+ - D-, no common mode) and FS / LS from the two
single-ended channels.  Unused channels off.
All inputs are 50 ohm (TekConnect).  The probe set (2026-12-04):
    P7350       differential, 5 GHz: HS on the live link (diff=).  Not for FS / LS (no VCRS).
    P6243       single-ended active, 1 MOhm, 1 GHz, through TCA-BNC, one per wire: FS / LS.
                HS through it works, but edges and mask are indicative only (bandwidth < 2.5 GHz).
    TCA-BNC     alone: 50 ohm BNC input, e.g. the USB-C -> SMA fixture: HS with load_ohm=50.
                FS / LS on it are refused.
Also known: TCA-SMA (50 ohm), P7240 (20 kohm, 4 GHz), TCA-1MEG (1 MOhm, 500 MHz).
Probe ID strings are matched by substring; not yet checked on the instrument.
"""
import time

import numpy as np

from . import waveform
from .driver import IScope
from .vxi11 import Vxi11, Vxi11Error

# s/div, record length, lowest accepted rate, shortest accepted record (s), V/div, position (div), offset (V), trigger (V)
# The record holds two periods of the preset's repeated packet (a full one at any trigger
# phase).  FS / LS: the offset centres the signal, because an active probe is linear only
# around its offset (P7240: +-2 V) and the clipping check does not see the probe overload.
SETUP = {
    "HS": (2e-6, 200000, 5e9, 11e-6, 0.12, -3.3, 0.0, 0.2),
    "FS": (40e-6, 500000, 1e9, 300e-6, 0.6, 0.0, 1.65, 1.6),
    "LS": (100e-6, 250000, 200e6, 900e-6, 0.6, 0.0, 1.65, 1.6),
}
# bandwidth of probes slower than the scope (substring of CH<x>:PRObe:ID:TYPe?)
PROBE_BW = {"1MEG": 500e6, "P6243": 1e9}
HS_DIFF = (2e-6, 200000, 5e9, 11e-6, 0.2, 0.0, 0.0, 0.2)      # differential probe: centred, +-1 V (open line 800 mV)


class TekTDS(IScope):
    def __init__(self, link, channels=(1, 2), bandwidth=None, load_ohm=None, trigger_timeout=10.0, sleep=time.sleep,
                 diff=None):
        """link: Vxi11 or anything with write / read / query / close.  diff: channel of a
        differential probe on D+ / D-, used for HS instead of `channels`"""
        if len(channels) != 2 or len(set(channels)) != 2 or not set(channels) <= {1, 2, 3, 4}:
            raise ValueError("two different channels 1..4 (D+, D-), not %s" % (channels,))
        if diff is not None and (diff not in (1, 2, 3, 4) or diff in channels):
            raise ValueError("the differential channel must be 1..4 and not one of %s, not %s" % (channels, diff))
        if diff is not None and load_ohm:
            raise ValueError("a differential probe is no %g ohm far-end load" % load_ohm)
        self.link, self.channels, self.load_ohm, self.diff = link, tuple(channels), load_ohm, diff
        self.trigger_timeout, self.sleep = trigger_timeout, sleep
        self.kind = None
        self._write("HEADer OFF")
        self.idn = self._query("*IDN?")
        f = [x.strip() for x in self.idn.split(",")]
        if len(f) < 2 or not f[0].upper().startswith("TEKTRONIX") or not f[1].upper().startswith(("TDS7", "CSA7")):
            raise waveform.WaveformError("not a TDS7000 / CSA7000 scope: %r" % self.idn)
        self.name = "%s %s" % (f[0].title(), f[1])
        used = self.channels + ((diff,) if diff else ())
        self.probe = {c: self._query("CH%d:PRObe:ID:TYPe?" % c).strip('"') for c in used}
        self.probes = [self.probe[c] for c in used]
        self.bw_given, self.active = bandwidth, self.channels
        self.bandwidth = self._bandwidth()

    def _bandwidth(self):
        """given bandwidth, limited by the slowest probe on the active channels"""
        bw = self.bw_given
        for c in self.active:
            p = self.probe[c].upper().replace(" ", "")
            for k, v in PROBE_BW.items():
                if k in p:
                    bw = min(bw or v, v)
        return bw

    # ---- link errors become WaveformError, as from every other IScope
    def _do(self, f, *a):
        try:
            return f(*a)
        except Vxi11Error as e:
            raise waveform.WaveformError("scope: %s" % e) from e

    def _write(self, text):
        self._do(self.link.write, text)

    def _query(self, text):
        return self._do(self.link.query, text)

    def _num(self, text):
        a = self._query(text)
        try:
            return float(a)
        except ValueError:
            raise waveform.WaveformError("scope: %s answered %r" % (text, a)) from None

    def settings(self):
        return dict(super().settings(), idn=self.idn, channels=list(self.channels), diff_channel=self.diff,
                    probes=self.probes)

    def close(self):
        self.link.close()

    def setup(self, kind):
        hs_diff = kind == "HS" and self.diff is not None
        div, points, min_rate, min_time, vdiv, pos, offset, level = HS_DIFF if hs_diff else SETUP[kind]
        self.active = (self.diff,) if hs_diff else self.channels
        self.bandwidth = self._bandwidth()
        if kind != "HS":
            if self.load_ohm:
                raise waveform.WaveformError("%s on %g ohm inputs would overload the driver: use high-impedance probes"
                                             % (kind, self.load_ohm))
            for c in self.channels:
                r = self._num("CH%d:PRObe:RESistance?" % c)
                if r < 1e4:
                    raise waveform.WaveformError("CH%d reports an input of %g ohm: %s needs a high-impedance probe"
                                                 % (c, r, kind))
        cmd = ["*CLS", "ACQuire:STATE OFF", "HORizontal:FASTframe:STATE OFF", "ACQuire:MODe SAMple",
               "ACQuire:SAMPlingmode RT", "ACQuire:STOPAfter SEQuence"]
        # the wanted channels first: one channel must stay on
        cmd += ["SELect:CH%d %s" % (c, "ON" if c in self.active else "OFF")
                for c in sorted((1, 2, 3, 4), key=lambda c: c not in self.active)]
        for c in self.active:
            cmd += ["CH%d:BANdwidth FULl" % c, "CH%d:COUPling DC" % c, "CH%d:SCAle %g" % (c, vdiv),
                    "CH%d:POSition %g" % (c, pos), "CH%d:OFFSet %g" % (c, offset)]
        a = self.active[0]
        cmd += ["HORizontal:MAIn:SCAle %g" % div, "HORizontal:RECOrdlength %d" % points, "HORizontal:MAIn:POSition 10",
                "TRIGger:A:TYPe EDGE", "TRIGger:A:EDGE:SOUrce CH%d" % a, "TRIGger:A:EDGE:COUPling DC",
                "TRIGger:A:EDGE:SLOpe RISe", "TRIGger:A:LEVel %g" % level, "TRIGger:A:MODe NORMal",
                "DATa:ENCdg RIBinary", "WFMOutpre:BYT_Nr 1", "DATa:STARt 1", "DATa:STOP %d" % 10 ** 8]
        for x in cmd:
            self._write(x)
        self._query("*OPC?")
        for c in self.active:
            x = self._num("CH%d:OFFSet?" % c)
            if abs(x - offset) > 0.1:
                raise waveform.WaveformError("scope: CH%d took an offset of %g V instead of %g V (probe or adapter range)"
                                             % (c, x, offset))
        n, rate = self._num("HORizontal:RECOrdlength?"), self._num("HORizontal:MAIn:SAMPLERate?")
        if rate < 0.99 * min_rate or n / rate < min_time:
            raise waveform.WaveformError("scope: %s needs >= %g MS/s and >= %g us, it took %g MS/s and %g us"
                                         % (kind, min_rate / 1e6, 1e6 * min_time, rate / 1e6, 1e6 * n / rate))
        self.kind = kind

    def acquire(self):
        if self.kind is None:
            raise waveform.WaveformError("scope: setup() first")
        self._write("ACQuire:STATE RUN")
        # polled, not *OPC?: a missing trigger would leave the query pending in the scope
        left = self.trigger_timeout
        while self._num("ACQuire:STATE?"):
            if left <= 0:
                self._write("ACQuire:STATE OFF")
                raise waveform.WaveformError("scope: no trigger within %g s" % self.trigger_timeout)
            self.sleep(0.05)
            left -= 0.05
        ch, axis = {}, None
        names = ("DIFF",) if self.active == (self.diff,) else ("DP", "DM")
        for name, c in zip(names, self.active):
            ch[name], ax = self._curve(c)
            axis = axis or ax
            if ax[1] != axis[1]:
                raise waveform.WaveformError("scope: channels with different sample intervals")
        return waveform.Waveform(axis[0], axis[1], ch, {"scope": self.name})

    def _curve(self, c):
        self._write("DATa:SOUrce CH%d" % c)
        ymult, yoff, yzero, dt, x0, pt = (self._num("WFMOutpre:%s?" % k)
                                          for k in ("YMUlt", "YOFf", "YZEro", "XINcr", "XZEro", "PT_Off"))
        self._write("CURVe?")
        raw = np.frombuffer(block(self._do(self.link.read)), dtype=np.int8)
        clipped = int(np.count_nonzero((raw == 127) | (raw == -128)))
        if clipped:
            raise waveform.WaveformError("scope: CH%d clipped (%d samples at the end of the range)" % (c, clipped))
        return yzero + ymult * (raw.astype(float) - yoff), (x0 - pt * dt, dt)


def block(b):
    """data of an IEEE 488.2 definite length block '#<digits><length><data>'"""
    try:
        if b[:1] != b"#":
            raise ValueError
        d = int(b[1:2])
        n = int(b[2:2 + d])
    except ValueError:
        raise waveform.WaveformError("scope: no binary block: %r" % b[:20]) from None
    if not n or len(b) < 2 + d + n:
        raise waveform.WaveformError("scope: waveform block of %d bytes, %d received" % (n, len(b) - 2 - d))
    return b[2 + d:2 + d + n]


def connect(host, device="inst0", port=None, **kw):
    """TekTDS over VXI-11"""
    try:
        link = Vxi11(host, device, port)
    except Vxi11Error as e:
        raise waveform.WaveformError("scope: %s" % e) from e
    try:
        return TekTDS(link, **kw)
    except Exception:
        link.close()
        raise

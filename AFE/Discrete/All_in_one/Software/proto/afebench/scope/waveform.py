"""afebench.scope.waveform - sampled waveforms and their import (E1)"""
import csv
import math
import re

import numpy as np


class WaveformError(Exception):
    pass


class Waveform:
    """uniformly sampled channels: t = t0 + dt * k, ch = {name: volts}"""

    def __init__(self, t0, dt, ch, meta=None):
        self.t0, self.dt = float(t0), float(dt)
        self.ch = {k: np.asarray(v, dtype=float) for k, v in ch.items()}
        self.meta = dict(meta or {})
        if not self.ch:
            raise WaveformError("no channels")
        if not self.dt > 0:
            raise WaveformError("sample interval must be positive")
        if len({len(v) for v in self.ch.values()}) != 1:
            raise WaveformError("channels of different length")
        if any(not np.all(np.isfinite(v)) for v in self.ch.values()):
            raise WaveformError("waveform has non-finite samples")

    def __len__(self):
        return len(next(iter(self.ch.values())))

    @property
    def t(self):
        return self.t0 + self.dt * np.arange(len(self))

    def pair(self, dp=None, dm=None):
        """(D+, D-) volts; default: the first two channels"""
        names = list(self.ch)
        if dp is None and dm is None:
            if len(names) < 2:
                raise WaveformError("two channels needed (D+ and D-), the file has %s" % names)
            dp, dm = names[:2]
        for n in (dp, dm):
            if n not in self.ch:
                raise WaveformError("no channel %r, the file has %s" % (n, names))
        return self.ch[dp], self.ch[dm]

    def scaled(self, k):
        return Waveform(self.t0, self.dt, {n: v * k for n, v in self.ch.items()}, self.meta)

    def deskewed(self, name, delay_s):
        """channel `name` arrives delay_s late: shift it back (linear interpolation)"""
        if name not in self.ch:
            raise WaveformError("no channel %r" % name)
        ch = dict(self.ch)
        ch[name] = np.interp(self.t + delay_s, self.t, self.ch[name])
        return Waveform(self.t0, self.dt, ch, self.meta)


def upsample(y, k, lobes=10):
    """sin(x)/x interpolation by the integer factor k (Kaiser window); len(y) * k samples.
    Valid when the scope's bandwidth is below half its sample rate."""
    y = np.asarray(y, dtype=float)
    if k <= 1:
        return y.copy()
    n = np.arange(-lobes * k, lobes * k + 1)
    h = np.sinc(n / k) * np.kaiser(len(n), 8.0)
    pad = np.concatenate([np.full(lobes, y[0]), y, np.full(lobes, y[-1])])
    z = np.zeros(len(pad) * k)
    z[::k] = pad
    out = np.convolve(z, h, "same")
    gain = np.array([h[(np.arange(len(h)) - lobes * k) % k == p].sum() for p in range(k)])
    out /= np.resize(gain, len(out))            # unity DC gain in every phase
    return out[lobes * k:(lobes + len(y)) * k]


def crossings(t, y, level, rising=None):
    """times where y crosses level (linear interpolation between samples)"""
    s = np.asarray(y) - level
    up = (s[:-1] < 0) & (s[1:] >= 0)
    dn = (s[:-1] >= 0) & (s[1:] < 0)
    i = np.where(up | dn if rising is None else (up if rising else dn))[0]
    return t[i] + (t[i + 1] - t[i]) * (-s[i] / (s[i + 1] - s[i]))


def edges(t, y, hyst, longest=None):
    """[(time of the zero crossing, rising, i_from, i_to)] of y going from beyond one
    hysteresis level to beyond the other: noise around an idle 0 V is no edge.  longest (s):
    a slower change went through an idle gap (end of one packet, start of the next), no edge"""
    state = np.where(y > hyst, 1, np.where(y < -hyst, -1, 0))
    k = np.where(state != 0)[0]
    if len(k) < 2:
        return []
    ch = np.where(state[k[:-1]] != state[k[1:]])[0]
    out = []
    for c in ch:
        a, b = int(k[c]), int(k[c + 1])
        if longest and (b - a) * (t[1] - t[0]) > longest:
            continue
        x = crossings(t[a:b + 1], y[a:b + 1], 0.0)
        out.append((float(np.mean(x)), bool(y[b] > 0), a, b))
    return out


# ---------------------------------------------------------------- import
def _num(s, comma):
    s = s.strip().strip('"')
    if comma:
        s = s.replace(",", ".")
    try:
        v = float(s)
    except ValueError:
        return None
    return v if math.isfinite(v) else None


def load_csv(path, names=None):
    """time + one or more channels.  Header lines in front (Tektronix, Keysight exports) are
    skipped; the last one names the channels when it fits.  ',' ';' or tab separated; with
    ';' or tab a decimal comma is accepted.  Uniform sampling is required."""
    with open(path, newline="", encoding="utf-8-sig", errors="replace") as f:
        lines = f.read().splitlines()
    probe = next((x for x in reversed(lines) if x.strip()), "")
    delim = ";" if ";" in probe else "\t" if "\t" in probe else ","
    rows = list(csv.reader(lines, delimiter=delim))
    comma = delim != "," and "," in probe
    data, head = [], None
    for r in rows:
        while r and not r[-1].strip():
            r = r[:-1]
        v = [_num(x, comma) for x in r]
        good = len(v) >= 2 and all(x is not None for x in v)
        if good and data and len(v) != len(data[0]):
            raise WaveformError("%s: row with %d columns after rows with %d" % (path, len(v), len(data[0])))
        if good:
            data.append(v)
        elif data and len(data) < 3:
            data, head = [], r                  # numbers inside the header
        elif data and r:
            raise WaveformError("%s: not a number in data row %d: %s" % (path, len(data) + 1, r[:3]))
        elif r:
            head = r
    if len(data) < 16:
        raise WaveformError("%s: no table 'time, channel, ...' found" % path)
    a = np.array(data)
    t = a[:, 0]
    dt = (t[-1] - t[0]) / (len(t) - 1)
    # exports round the time column: allow half a sample of error, no more
    if not dt > 0 or np.max(np.abs(t - (t[0] + dt * np.arange(len(t))))) > 0.5 * dt:
        raise WaveformError("%s: time column is not uniform (segmented or rounded export?)" % path)
    n = a.shape[1] - 1
    if names is None:
        names = [x.strip() for x in head[1:]] if head and len(head) == n + 1 else []
        if len(set(names)) != n or not all(re.search(r"[A-Za-z]", x) for x in names):
            names = ["CH%d" % (i + 1) for i in range(n)]
    return Waveform(t[0], dt, {names[i]: a[:, i + 1] for i in range(n)}, {"file": str(path)})


def save_csv(path, wf):
    with open(path, "w", newline="") as f:
        w = csv.writer(f)
        w.writerow(["TIME"] + list(wf.ch))
        for row in zip(wf.t, *wf.ch.values()):
            w.writerow(["%.12e" % row[0]] + ["%.6e" % v for v in row[1:]])


def load_spice(path, dp, dm, dt=10e-12):
    """ngspice wrdata file with a name row (Transmitter/sim/results/*/wave.txt), resampled"""
    with open(path) as f:
        names = f.readline().split()
    cols = [names.index("time"), names.index("v(%s)" % dp), names.index("v(%s)" % dm)]
    a = np.loadtxt(path, skiprows=1, usecols=cols)
    t = np.arange(a[0, 0], a[-1, 0], dt)
    return Waveform(t[0], dt, {"DP": np.interp(t, a[:, 0], a[:, 1]), "DM": np.interp(t, a[:, 0], a[:, 2])},
                    {"file": str(path)})

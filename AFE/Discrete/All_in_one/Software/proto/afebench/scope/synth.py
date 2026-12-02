"""afebench.scope.synth - test signals with known parameters and a scope front-end model"""
import numpy as np

from .. import usb
from .waveform import Waveform

UI = 1 / 480e6
ERF_1090 = 2.5631               # 10-90 % time of a Gaussian edge / its sigma


def _gauss(y, sigma):
    """Gaussian low pass, sigma in samples"""
    if sigma < 1e-3:
        return y
    n = np.arange(-int(6 * sigma) - 1, int(6 * sigma) + 2)
    h = np.exp(-0.5 * (n / sigma) ** 2)
    return np.convolve(np.pad(y, len(n) // 2, "edge"), h / h.sum(), "valid")


def _step(levels, times, t):
    """levels[i] from times[i] on, sampled at t with sub-sample edge position"""
    i = np.searchsorted(times, t, "right") - 1
    y = np.asarray(levels, float)[np.clip(i, 0, len(levels) - 1)]
    dt = t[1] - t[0]
    for k in range(1, len(times)):              # the sample around each edge gets the area
        j = int(round((times[k] - t[0]) / dt))
        if 0 <= j < len(t):
            f = (times[k] - (t[j] - dt / 2)) / dt
            y[j] = levels[k - 1] * f + levels[k] * (1 - f)
    return y


def hs(pkt=usb.TEST_PACKET, amp=0.4, t_edge=550e-12, ppm=0.0, jitter=0.0, count=1, gap_ui=64, dt=10e-12, cm=0.0,
       lead=0, lag=0, sync=True):
    """DP / DM of `count` HS packets: level amp on the driven wire, Gaussian edges (10-90 %
    t_edge), rate offset, sinusoidal jitter (peak, s; period 37.3 UI), 8 bit EOP;
    lead bits of J before the SYNC, lag bits of the last level after the EOP"""
    ui = UI / (1 + ppm * 1e-6)
    lv, ts, t = [0], [0.0], 40 * ui
    line = usb.line_bits(pkt, hs=True, sync=sync)
    for _ in range(count):
        if lead:
            lv.append(1)
            ts.append(t)
            t += lead * ui
        for i, b in enumerate(line):
            s = 1 if b else -1
            if s != lv[-1]:
                lv.append(s)
                ts.append(t + i * ui + jitter * np.sin(2 * np.pi * i / 37.3))
        t += (len(line) + lag) * ui
        lv.append(0)
        ts.append(t)
        t += gap_ui * ui
    x = np.arange(0, t, dt)
    d = _gauss(_step(lv, ts, x), t_edge / ERF_1090 / dt)
    a = np.abs(_gauss(_step(np.abs(lv), ts, x), t_edge / ERF_1090 / dt))
    return Waveform(0, dt, {"DP": amp * (a + d) / 2 + cm, "DM": amp * (a - d) / 2 + cm})


def fsls(pkt=usb.data("DATA0", bytes([0x12, 0x34, 0xFF, 0x0F, 0xF0, 0x3C])), speed="FS", tr=10e-9, tf=10e-9, voh=3.2, vol=0.1, skew=0.0, ppm=0.0, dt=0.5e-9):
    """DP / DM of one FS / LS packet with linear edges: 10-90 % tr, tf, the falling wire
    later by skew (its mid-point relative to the rising one): moves VCRS"""
    tb = {"FS": 1 / 12e6, "LS": 1 / 1.5e6}[speed] / (1 + ppm * 1e-6)
    bits, lev, ones = [0] * 7 + [1], 1, 0
    for byte in pkt:
        for i in range(8):
            b = (byte >> i) & 1
            bits.append(b)
            ones = ones + 1 if b else 0
            if ones == 6:
                bits.append(0)
                ones = 0
    line = []
    for b in bits:
        lev = lev if b else 1 - lev
        line.append((lev, 1 - lev))
    line = [(1, 0)] * 6 + line + [(0, 0)] * 2 + [(1, 0)] * 12
    if speed == "LS":
        line = [(m, p) for p, m in line]
    x = np.arange(0, len(line) * tb, dt)
    out = []
    for w in (0, 1):
        tp, vp = [0.0], [line[0][w]]
        for i in range(1, len(line)):
            a, b = line[i - 1][w], line[i][w]
            if a != b:
                full = (tr if b else tf) / 0.8
                mid = i * tb + (0 if b else skew)
                tp += [mid - full / 2, mid + full / 2]
                vp += [a, b]
        out.append(vol + (voh - vol) * np.interp(x, tp, vp))
    return Waveform(0, dt, {"DP": out[0], "DM": out[1]})


def scope(wf, rate, rise, noise=0.0, bits=8, full_scale=1.2, jitter=0.0, phase=0.0, seed=1):
    """what a scope records: Gaussian front end with 10-90 % rise time `rise`, sampling at
    `rate` (phase 0..1 of a sample), noise (V rms per channel), aperture jitter (s rms),
    quantization to `bits` over full_scale (V, centred on 0).  An approximation: real
    front ends are flatter and steeper than a Gaussian."""
    rng = np.random.default_rng(seed)
    t = np.arange(wf.t0 + phase / rate, wf.t[-1], 1 / rate)
    ts = t + (rng.normal(0, jitter, len(t)) if jitter else 0)
    lsb = full_scale / 2 ** bits
    ch = {}
    for n, v in wf.ch.items():
        y = np.interp(ts, wf.t, _gauss(v, rise / ERF_1090 / wf.dt))
        if noise:
            y = y + rng.normal(0, noise, len(y))
        ch[n] = np.clip(np.round(y / lsb), -2 ** (bits - 1), 2 ** (bits - 1) - 1) * lsb if bits else y
    return Waveform(t[0], 1 / rate, ch, wf.meta)

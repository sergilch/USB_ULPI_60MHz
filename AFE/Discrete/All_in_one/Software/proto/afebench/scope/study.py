"""afebench.scope.study - what a given oscilloscope would report for a known HS signal

The signal (by default the simulated transmitter, else a synthetic one) goes through
synth.scope() and the same analysis as a real acquisition.  Rise times are the vendors'
typical / calculated 10-90 % values.  A Gaussian front end, 2 mV rms noise per channel,
8 bits and 1.5 ps rms sampling jitter are assumptions: no probe, cable or fixture.
"""
import os

from ..results import Result
from . import hs, synth, waveform

# name -> (bandwidth Hz, sample rate with two channels, 10-90 % rise time s)
SCOPES = {
    "ideal": (None, 50e9, 1e-12),
    "MDO34 350 MHz": (350e6, 2.5e9, 1.14e-9),
    "MDO34 500 MHz": (500e6, 2.5e9, 800e-12),
    "MDO34 1 GHz": (1e9, 5e9, 400e-12),
    "DPO7104": (1e9, 10e9, 350e-12),            # 0.35 / bandwidth, not from a data sheet
    "DSO9104A": (1e9, 20e9, 253e-12),
    "DPO7254": (2.5e9, 20e9, 140e-12),          # 0.35 / bandwidth, not from a data sheet
    "DSO9254A": (2.5e9, 20e9, 142e-12),
    "TDS7404": (4e9, 10e9, 100e-12),            # the bench scope, 50 ohm inputs (TCA-SMA)
    "TDS7404 + TCA-1MEG": (500e6, 10e9, 700e-12),   # 0.35 / bandwidth, not from a data sheet
}
SPICE = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "..", "..", "..",
                                      "Transmitter", "sim", "results", "eye_BFT92", "wave.txt"))


def source():
    """(waveform, name): near-end SPICE waveform of the transmitter when it is there"""
    if os.path.exists(SPICE):
        return waveform.load_spice(SPICE, "np", "nm"), "SPICE eye_BFT92 near end"
    return synth.hs(t_edge=595e-12), "synthetic 595 ps"


def run(wf=None, name="", acquisitions=8, template=1, scopes=None):
    """Result with one row per scope; eyes: {scope: packets} for the drawings"""
    if wf is None:
        wf, name = source()
    r = Result("E-STUDY", "oscilloscope comparison on a known HS signal",
               settings=dict(source=name, acquisitions=acquisitions, template=str(template), noise_mV=2, bits=8),
               columns=["scope", "GSa_s", "rise_ps", "fall_ps", "v_j_mV", "eye_height_mV", "jitter_pp_ps",
                        "jitter_rms_ps", "mask_hits", "mask_margin_pct"])
    eyes = {}
    for s, (bw, rate, tr) in (scopes or SCOPES).items():
        ideal = bw is None
        acq = [synth.scope(wf, rate, tr, noise=0 if ideal else 2e-3, bits=0 if ideal else 8,
                           jitter=0 if ideal else 1.5e-12, phase=i / acquisitions, seed=i)
               for i in range(1 if ideal else acquisitions)]
        pks = [p for w in acq for p in hs.packets(w)]
        if not pks:
            r.note("%s: no packet found" % s)
            continue
        m, k = hs.measure(pks), hs.mask_test(pks, template)
        eyes[s] = pks
        r.add(s, rate / 1e9, *(None if x is None else 1e12 * x for x in (m["rise"], m["fall"])), 1e3 * m["v_j"],
              1e3 * m["eye_height"], 1e12 * m["jitter_pp"], 1e12 * m["jitter_rms"], k["hits"] + k["peak_hits"],
              k["margin_pct"])
    r.note("front ends modelled as Gaussian low passes; probe, cable and fixture not included")
    return r, eyes

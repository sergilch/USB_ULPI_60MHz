"""afebench.scope - oscilloscope module (SOFTWARE_PLAN.md 3.10, phase S8); needs numpy

    waveform.py   E1  Waveform, CSV and ngspice import, differential, sin(x)/x upsampling
    hs.py         E3-E5  HS: packets, clock recovery, eye, mask test, levels, edges, jitter
    fsls.py       E6  FS / LS: edges, matching, VCRS, SE0, rate
    draw.py       E9  eye as PNG / SVG
    synth.py      test signals with known parameters, model of a scope front end
    driver.py     IScope; waveforms from files, from a folder the operator fills, simulated
    runs.py       E7, E8  eye per TX_AMP / TX_LEAD / termination, FS / LS run, comparison
    study.py      what a given scope would report for the simulated transmitter

No I/O to an instrument yet: the live driver (E2) waits for the choice of the scope.
"""

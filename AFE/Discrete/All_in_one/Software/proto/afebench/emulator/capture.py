"""afebench.emulator.capture - synthetic RX capture buffer from the line state

Builds the 2^AW capture words {DISC_A, SQUELCH_A, slave, master} x 8 samples the
way rx_capture.v stores them, from what the TX of the line sends at trigger time:

  * packets (usb.tx_packet + SYNC + EOP, NRZI) repeat with the TX cycle time;
    line patterns (Test_J / K, chirp) are a constant level for the packet time
  * edges get Gaussian jitter (BoardParams.rx_jitter_ps, plus the cable's) and the
    TX / RX rate offset: BoardParams.rx_ppm on one board, the difference of the two
    boards' clk_ppm over a cable; the amplitude is the one at this board (cable loss)
  * FS / LS: the EOP's two SE0 bits read as K on RX_OUT (differential comparator at
    0 V: an assumption, S3 checks it), then J
  * master and slave sample RX_OUT at 960 MS/s each, delayed by TAP x 78.125 ps;
    the decoder interleaves s0 m0 s1 m1, which is uniform only when the slave is
    0.52 ns (about 7 taps) behind the master - so a TAP_S sweep finds an optimum
  * SQUELCH_A falls t_on after the first edge and rises t_off after the EOP when
    the amplitude exceeds the squelch trip; DISC_A rises during packets above the
    disconnect trip (as in the rx_fpga_top testbench: t_on 11 ns, t_off 20 ns)
The trigger (squelch fall, disc rise, RX_OUT edge) is placed at word PRE of the
dump, as in hardware; IMMEDIATE starts at an arbitrary phase.
"""
import bisect
import random

from .. import usb

T_WORD = 8 / 0.96            # ns per capture word (8 samples at 960 MS/s)
T_S = 1 / 0.96               # ns per master / slave sample
TAP_NS = 0.078125
T_ON, T_OFF, T_DISC = 11.0, 20.0, 4.0


def _packet_edges(bits, t0, ui, jitter, rng):
    """line levels -> [(t, level)] transitions starting from idle J (level 1)"""
    out, level = [], 1
    if bits and all(b == bits[0] for b in bits):     # line pattern (Test_J / K, chirp): one level
        if bits[0] != 1:
            out = [(t0, bits[0]), (t0 + len(bits) * ui, 1)]
        return out
    for i, b in enumerate(bits):
        if b != level:
            out.append((t0 + i * ui + rng.gauss(0.0, jitter), b))
            level = b
    if level != 1:                                   # back to idle J after the EOP
        out.append((t0 + len(bits) * ui + rng.gauss(0.0, jitter), 1))
    return out


def build(board, rx_regs, trig_src, n_words, seed=0, talker=None):
    """-> list of n_words capture words (index 0 = first word of the dump); talker =
    the board whose TX the line carries (default: the one driving now)"""
    p = board.p
    rng = random.Random(seed)
    if talker is None:
        talker = board.line.recent_talker(board.now())
    tx = talker.blocks["TX"].model if talker is not None else None
    pre = rx_regs.get("PRE")
    tap_m, tap_s = rx_regs.get("TAP_M"), rx_regs.get("TAP_S")
    total_ns = n_words * T_WORD
    amp = board.line.amplitude_mv(board, talker)
    cable = board.line.cable if tx is not None and tx.board is not board else None
    ppm = p.rx_ppm if tx is None or tx.board is board else tx.board.p.clk_ppm - p.clk_ppm
    jitter = (p.rx_jitter_ps ** 2 + (cable.jitter_ps ** 2 if cable else 0.0)) ** 0.5 * 1e-3
    sq_trip = p.sq_ratio * rx_regs.get("DAC_SQ")
    dc_trip = p.dc_ratio * rx_regs.get("DAC_DC")
    edges, sq_low, dc_high = [], [], []             # sorted edge list, (t_fall, t_rise) windows
    if tx is not None and amp > 0:
        speed = tx.speed()
        ui = 1e3 / {0: 480.0, 1: 12.0, 2: 1.5, 3: 12.0}[speed] * (1 - ppm * 1e-6)
        pat = tx.regs.f("PATTERN", "PATTERN")
        pkt = usb.tx_packet(pat, tx.regs.get("LEN"), bytes(tx.buf))
        sync = not tx.regs.f("CTRL", "SYNC_DIS")
        if pkt is not None:
            bits = usb.line_bits(pkt, hs=(speed == 0), sync=sync)
            if speed != 0:
                bits = bits + [0, 0]                 # SE0 EOP, seen as K
        else:
            lvl = 1 if pat == 2 else 0
            bits = [lvl] * max(8, int(round(tx.packet_time() * 1e9 / ui)))
        dur = len(bits) * ui
        cycle = tx.cycle_time() * 1e9 * (1 - ppm * 1e-6) if tx.regs.f("CTRL", "RPT") else 1e12
        # where the trigger event of the first packet in the window lands
        t_trig = pre * T_WORD
        if trig_src == 0:
            first = t_trig - 0.37 * min(cycle, total_ns)
        else:
            first_edge_off = next((i for i, b in enumerate(bits) if b == 0), 0) * ui
            off = {1: T_ON, 2: T_DISC, 3: 0.0}[trig_src]
            first = t_trig - off - first_edge_off
        k0 = -int(first // cycle) - 1 if cycle < 1e11 else 0
        k = k0
        while True:
            t0 = first + k * cycle
            if t0 > total_ns:
                break
            if t0 + dur + T_OFF > 0:
                es = _packet_edges(bits, t0, ui, jitter, rng)
                edges += es
                t_first = es[0][0] if es else t0
                t_end = t0 + dur
                if amp > sq_trip:
                    sq_low.append((t_first + T_ON, t_end + T_OFF))
                if amp > dc_trip:
                    dc_high.append((t_first + T_DISC, t_end + T_DISC))
            k += 1
            if cycle >= 1e11:
                break
    edges.sort()
    et = [e[0] for e in edges]
    ev = [e[1] for e in edges]

    def level(t):
        i = bisect.bisect_right(et, t) - 1
        return ev[i] if i >= 0 else 1

    n = n_words * 8

    def paint(wins, inside_val):
        arr = bytearray([1 - inside_val]) * n
        for a, b in wins:
            i0, i1 = max(0, int(a / T_S) + 1), min(n, int(b / T_S) + 1)
            if i1 > i0:
                arr[i0:i1] = bytes([inside_val]) * (i1 - i0)
        return arr
    sqa = paint(sq_low, 0)                           # SQUELCH_A = 1 when idle
    dca = paint(dc_high, 1)

    words = []
    dm, ds = tap_m * TAP_NS, tap_s * TAP_NS + p.rx_skew_ps * 1e-3
    for w in range(n_words):
        m = s = sq = dc = 0
        for i in range(8):
            j = w * 8 + i
            tc = j * T_S                             # sample clock edge of pair i
            if level(tc - ds):                       # slave: the more delayed path, older value
                s |= 1 << i
            if level(tc - dm):
                m |= 1 << i
            sq |= sqa[j] << i
            dc |= dca[j] << i
        words.append(m | (s << 8) | (sq << 16) | (dc << 24))
    return words

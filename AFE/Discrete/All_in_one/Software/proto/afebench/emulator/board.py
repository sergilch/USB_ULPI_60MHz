"""afebench.emulator.board - one emulated all-in-one board behind its USB-UART

    from afebench.emulator import AioBoard
    from afebench.transport import EmulatorTransport
    board = AioBoard(sw=3)                     # SW1:SW0 = 11: CDR on the UART
    link = EmulatorTransport(board)

AioBoard.rx_byte(b, t) takes one byte from the PC (fully received at time t)
and returns the board's answer bytes as (t_arrival, byte).  The block select
follows aio_uart_sel: a switch change takes effect only after the switches and
both UART lines have been quiet for 2^16 clk60 cycles (1.09 ms).  The line
(D+ / D-) is a Line object, shared by the boards on one cable (S2b).

Fault injection (SOFTWARE_PLAN.md 4.5), all one-shot unless noted:
    board.faults.drop_replies = n        the next n reply bytes are lost
    board.faults.garbage = [0xAA]        bytes inserted before the next reply
    board.faults.mute_until = t          no replies before virtual time t
    board.faults.dump_drop_at = i        byte i of the next dump is lost
    board.faults.random_writes = n       n random W frames decoded from a floating uart_rxd
"""
import random
from dataclasses import dataclass, field

from .. import regmap
from .models import CdrModel, PllModel, RxModel, TxModel
from .regfile import RegFile

SETTLE_S = (1 << 16) / 60e6


@dataclass
class BoardParams:
    """the 'unknown' real values of one board, which bring-up and calibration find"""
    seed: int = 1
    sq_ratio: float = 0.095        # squelch trip / V_SQ (simulated 0.093)
    dc_ratio: float = 0.470        # disconnect trip / V_DISC (simulated ~0.475)
    pll_v480: float = 3.20         # VTUNE at 480 MHz
    pll_kvco: float = 20e6         # Hz / V
    pll_t_lock: float = 64e-6      # usb_pll_lock_det lock after PLL_EN
    pll_t_dld: float = 18e-6       # ADF4002 digital lock detect
    pll_replica_gain: float = 0.975  # CDR_CH_OUT_PLL / VTUNE
    ext_ref_hz: float = 26e6       # what is fed into the PLL SMA input
    cdr_offset_ppm: float = 350.0  # replica VCO error at the reset DAC values
    cdr_kc: float = 14e6           # Hz / V, coarse
    cdr_kva: float = -20e6         # Hz / V, V_A
    cdr_open_coarse_v: float = 3.12  # coarse input with the source switch open (bias)
    cdr_pull_ppm: float = 2500.0   # lock range of the first-order loop
    cdr_eye_center: int = 19
    cdr_eye_half: int = 7
    rx_jitter_ps: float = 60.0     # RMS edge jitter of RX_OUT in captures
    rx_ppm: float = 30.0           # TX bit rate against the capture clock: lets the edges slide over
                                   # the 0.52 ns sample grid (on one FPGA it may be 0; S3 finds out)
    rx_skew_ps: float = 60.0       # slave path minus master path delay at equal taps (best TAP_S - TAP_M = 6)
    host_load: bool = False        # R134 / R135 (45 ohm to GND) fitted
    vbus: bool = False             # nobody supplies VBUS on the bench


@dataclass
class Faults:
    drop_replies: int = 0
    garbage: list = field(default_factory=list)
    mute_until: float = -1.0
    dump_drop_at: int = -1
    random_writes: int = 0


class Line:
    """D+ / D- shared by the boards attached to one cable (one board: no cable)"""

    def __init__(self):
        self.boards = []

    def attach(self, board):
        self.boards.append(board)
        board.line = self

    def _txs(self, t):
        out = []
        for b in self.boards:
            tx = b.blocks["TX"].model
            tx.advance(t)
            out.append((b, tx))
        return out

    def talkers(self, t):
        return [b for b, tx in self._txs(t) if tx.drives_line(t) and tx.speed() == 0]

    def hs_active(self, t):
        return bool(self.talkers(t))

    def hs_bursts(self, t):
        return sum(tx.hs_bursts for _, tx in self._txs(t))

    def hs_amplitude_mv(self, at_board=None):
        """single-ended HS level: driver current into the parallel terminations"""
        loads = []
        for b in self.boards:
            if b.blocks["TX"].regs.f("TERM", "HS_TERM_EN"):
                loads.append(45.0)
            if b.p.host_load:
                loads.append(45.0)
        cur = max((b.blocks["TX"].model.hs_current_ma() for b in self.boards
                   if b.blocks["TX"].model.drives_line(b.blocks["TX"].model.t)), default=0.0)
        if cur == 0:
            return 0.0
        if not loads:
            return 1000.0                  # unterminated current source: near the rail
        r = 1.0 / sum(1.0 / x for x in loads)
        return cur * r

    def fs_levels(self):
        dp = any(b.blocks["TX"].regs.f("TERM", "DP_PULLUP_EN") for b in self.boards)
        return int(dp), 0                   # no D- pull-up on the board


class _Block:
    def __init__(self, rb, model, baud):
        self.rb = rb
        self.model = model
        self.regs = RegFile(rb, model, baud)
        model.regs = self.regs


class AioBoard:
    ORDER = ("TX", "RX", "PLL", "CDR")      # SW1:SW0 = 0..3

    def __init__(self, sw=0, params=None, name="A", baud=921600):
        self.name = name
        self.p = params or BoardParams()
        self.rng = random.Random(self.p.seed)
        self.baud = baud
        self.bt = 10.0 / baud
        self.faults = Faults()
        models = {"TX": TxModel(self), "RX": RxModel(self), "PLL": PllModel(self), "CDR": CdrModel(self)}
        self.blocks = {n: _Block(regmap.BLOCKS[n], models[n], baud) for n in self.ORDER}
        for b in self.blocks.values():
            if b.rb.name == "TX":
                b.model.update_dac()
        Line().attach(self)
        self.sw = sw
        self.sel = sw
        self.t_sw = 0.0
        self.last_rx_end = 0.0
        self.last_tx_end = 0.0
        self.t = 0.0
        self.pending = []                   # (t, fn) scheduled actions
        self.dump_count = 0
        self.clock = None                   # set by the transport (shared virtual clock)

    @property
    def vbus(self):
        return int(self.p.vbus)

    @property
    def selected(self):
        return self.ORDER[self.sel]

    # ---- switches ----
    def now(self):
        return self.clock.now() if self.clock is not None else self.t

    def set_switches(self, sw, t=None):
        """flip SW1:SW0 now (or at virtual time t, see schedule())"""
        self.sw = sw & 3
        self.t_sw = self.now() if t is None else t

    def schedule(self, t, fn):
        self.pending.append((t, fn))
        self.pending.sort(key=lambda x: x[0])

    def _update_select(self, t):
        if self.sel != self.sw:
            quiet_from = max(self.t_sw, self.last_rx_end, self.last_tx_end)
            if t - quiet_from >= SETTLE_S:
                self.sel = self.sw

    def advance(self, t):
        while self.pending and self.pending[0][0] <= t:
            tp, fn = self.pending.pop(0)
            self._update_select(tp)
            fn()
        self._update_select(t)
        for b in self.blocks.values():
            b.model.advance(t)
        self.t = max(self.t, t)

    def take_output(self):
        return []

    # ---- UART ----
    def rx_byte(self, b, t):
        t_start = t - self.bt
        while self.pending and self.pending[0][0] <= t_start:
            tp, fn = self.pending.pop(0)
            self._update_select(tp)
            fn()
        self._update_select(t_start)
        self.last_rx_end = t
        self.t = max(self.t, t)
        if self.faults.random_writes:
            self._noise_writes(t)
        blk = self.blocks[self.selected]
        was_dump_busy = t < blk.regs.d_busy_until
        out = blk.regs.rx_byte(b, t)
        if out and not was_dump_busy and len(out) > 1:
            self.dump_count += 1
            if self.faults.dump_drop_at >= 0:
                i = self.faults.dump_drop_at
                if i < len(out):
                    out = out[:i] + out[i + 1:]
                self.faults.dump_drop_at = -1
        out = self._apply_faults(out, t)
        if out:
            self.last_tx_end = max(self.last_tx_end, out[-1][0])
        return out

    def _apply_faults(self, out, t):
        f = self.faults
        if not out:
            return out
        if t < f.mute_until:
            return []
        if f.drop_replies:
            k = min(f.drop_replies, len(out))
            f.drop_replies -= k
            out = out[k:]
        if f.garbage:
            t0 = out[0][0] if out else t
            g = [(t0 - (len(f.garbage) - i) * self.bt, x) for i, x in enumerate(f.garbage)]
            f.garbage = []
            out = g + out
        return out

    def _noise_writes(self, t):
        """a floating uart_rxd decoded as W frames (FW-6 removes the cause)"""
        blk = self.blocks[self.selected]
        while self.faults.random_writes:
            self.faults.random_writes -= 1
            regs = [r for r in blk.rb.registers if r.access == "rw"]
            r = self.rng.choice(regs)
            for byte in (0x57, r.addr, self.rng.randrange(256)):
                blk.regs.rx_byte(byte, t)

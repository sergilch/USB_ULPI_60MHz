"""afebench.emulator.board - one emulated all-in-one board behind its USB-UART

    from afebench.emulator import AioBoard
    from afebench.transport import EmulatorTransport
    board = AioBoard(sw=3)                     # SW1:SW0 = 11: CDR on the UART
    link = EmulatorTransport(board)

AioBoard.rx_byte(b, t) takes one byte from the PC (fully received at time t)
and returns the board's answer bytes as (t_arrival, byte).  The block select
follows aio_uart_sel: a switch change takes effect only after the switches and
both UART lines have been quiet for 2^16 clk60 cycles (1.09 ms).  The line
(D+ / D-) is a Line object, shared by the boards on one cable (S2b):

    a, b = AioBoard(name="A"), AioBoard(name="B", params=BoardParams(clk_ppm=40))
    line = connect(a, b, Cable(length_m=1.0, loss_db=1.0))
    clock = VirtualClock(); ta = EmulatorTransport(a, clock=clock); tb = EmulatorTransport(b, clock=clock)

The line records every start of a TX while another board drives it
(line.collisions): the TX interlock of the two-board session must keep it empty.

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
CMD_TIMEOUT_S = (1 << 20) / 60e6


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
    clk_ppm: float = 0.0           # this board's clock (ZedBoard oscillator) against nominal: TX bit rate,
                                   # capture clock, FPGA pattern of the CDR
    host_load: bool = False        # R134 / R135 (45 ohm to GND) fitted
    vbus: bool = False             # nobody supplies VBUS on the bench


@dataclass
class Faults:
    drop_replies: int = 0
    garbage: list = field(default_factory=list)
    mute_until: float = -1.0
    dump_drop_at: int = -1
    random_writes: int = 0
    old_fw: bool = False            # bitstream without FW-1 (select), FW-3 (timeout), FW-7 (CRC)


@dataclass
class Cable:
    """USB-C to USB-C cable between two boards (entered by the user for the report)"""
    name: str = "USB-C 1 m"
    length_m: float = 1.0
    loss_db: float = 1.0           # HS amplitude loss end to end
    jitter_ps: float = 20.0        # added RMS jitter (ISI) at the far end
    delay_ns: float = 5.0

    @property
    def gain(self):
        return 10 ** (-self.loss_db / 20.0)


FS_SWING_MV = 3300.0               # FS / LS driver: full swing, far above every trip


class Line:
    """D+ / D- shared by the boards attached to one cable (one board: no cable)"""

    def __init__(self, cable=None):
        self.boards = []
        self.cable = cable
        self.dm_pullup = False      # 1.5 k D- pull-up on the test fixture (LS device)
        self.collisions = []        # (t, starting board, boards already driving)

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

    def drivers(self, t=None):
        """boards whose TX drives the line (any speed)"""
        return [b for b, tx in (self._txs(t) if t is not None else
                                [(b, b.blocks["TX"].model) for b in self.boards]) if tx.drives_line(tx.t)]

    def talkers(self, t):
        return [b for b, tx in self._txs(t) if tx.drives_line(t) and tx.speed() == 0]

    def active(self, t):
        return bool(self.drivers(t))

    def hs_active(self, t):
        return bool(self.talkers(t))

    def hs_bursts(self, t):
        return sum(tx.hs_bursts for _, tx in self._txs(t))

    def bursts(self, t):
        """packets / line patterns of any speed put on the line (squelch, disconnect, edge)"""
        return sum(tx.bursts for _, tx in self._txs(t))

    def note_start(self, board, t):
        others = [b.name for b in self.drivers(t) if b is not board]
        if others:
            self.collisions.append((t, board.name, others))

    def recent_talker(self, t, window=0.005):
        """the board driving the line, or the one whose single-shot TX ended within
        `window` (the RX sees a packet when it has finished: chirp, single packet)"""
        drv = self.drivers(t)
        if drv:
            return drv[0]
        for b in self.boards:
            tx = b.blocks["TX"].model
            if tx.t_stop >= t - window and not tx.regs.f("CTRL", "DRV_DIS"):
                return b
        return None

    def amplitude_mv(self, at_board=None, talker=None):
        """level seen at at_board: FS / LS swing, or the HS driver current into the parallel
        terminations; through the cable when the talker is the other board"""
        if talker is None:
            drv = self.drivers()
            if not drv:
                return 0.0
            talker = drv[0]
        tx = talker.blocks["TX"].model
        if tx.speed() != 0:
            v = FS_SWING_MV
        else:
            loads = []
            for b in self.boards:
                if b.blocks["TX"].regs.f("TERM", "HS_TERM_EN"):
                    loads.append(45.0)
                if b.p.host_load:
                    loads.append(45.0)
            cur = tx.hs_current_ma()
            v = 1000.0 if not loads else cur / sum(1.0 / x for x in loads)   # unterminated: near the rail
        if at_board is not None and talker is not at_board and self.cable is not None:
            v *= self.cable.gain
        return v

    def hs_amplitude_mv(self, at_board=None):
        """HS level only (0 while nobody drives at HS)"""
        drv = self.drivers()
        if not drv or drv[0].blocks["TX"].model.speed() != 0:
            return 0.0
        return self.amplitude_mv(at_board)

    def fs_levels(self):
        dp = any(b.blocks["TX"].regs.f("TERM", "DP_PULLUP_EN") for b in self.boards)
        return int(dp), int(self.dm_pullup)          # D- pull-up only on the LS fixture


def connect(a, b, cable=None):
    """put boards a and b on one line through a cable (replaces their own lines)"""
    line = Line(cable or Cable())
    for x in (a, b):
        line.attach(x)
    return line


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
        self.sw_l = sw                      # last settled switch position
        self.ovr = False                    # selected over the UART (FW-1)
        self.ss = 0                         # position in the select sequence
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
        if self.sel != self.sw or self.sw_l != self.sw:
            quiet_from = max(self.t_sw, self.last_rx_end, self.last_tx_end)
            if t - quiet_from >= SETTLE_S:
                if not self.ovr or self.sw != self.sw_l:
                    self.sel, self.ovr = self.sw, False
                self.sw_l = self.sw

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
    def _select_byte(self, b, idle):
        """aio_uart_sel: 53h A5h 30h+k / 2Dh, each byte started at a frame boundary"""
        last = idle and self.ss == 2
        self.ss = 0 if not idle else 1 if b == 0x53 else 2 if self.ss == 1 and b == 0xA5 else 0
        if last and 0x30 <= b <= 0x33:
            self.sel, self.ovr = b & 3, True
        elif last and b == 0x2D:
            self.ovr = False

    def rx_byte(self, b, t):
        t_start = t - self.bt
        if not self.faults.old_fw and t_start - self.last_rx_end > CMD_TIMEOUT_S:
            self.ss = 0
            for x in self.blocks.values():
                x.regs.cst = 0                                  # command timeout (FW-3)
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
        idle = blk.regs.cst == 0 and t_start >= blk.regs.d_busy_until
        out = blk.regs.rx_byte(b, t)
        if not self.faults.old_fw:
            self._select_byte(b, idle)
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

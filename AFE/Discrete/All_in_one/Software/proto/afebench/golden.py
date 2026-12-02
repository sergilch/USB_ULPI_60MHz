"""afebench.golden - golden data for the C++ parity tests (SOFTWARE_PLAN.md 8, S4)

A golden file (shared/golden/*.json) holds a scenario as a list of operations, the
transcript the prototype recorded while running it against the emulator, and the
result of every operation:

    {"version": 2, "name": ..., "board": {BoardParams}, "sw": 0,
     "ops": [["identify"], ["drv", "TX", "preset", "hs_test_packet"], ...],
     "results": [...], "transcript": {RecordingTransport.transcript()}}

The C++ tests (win/tests/test_golden.cpp) run the same operations twice:
  * against ReplayTransport(transcript): the C++ protocol, drivers and decoder must
    send the same bytes and compute the same results (floats to 1e-9 relative);
  * against the C++ emulator: it must produce the same transcript (exact port).

Operations (one interpreter here, one in C++; keep both in step):
    ["identify"] ["read_id"] ["resync"] ["stats"] ["sleep", dt]
    ["read_regs", BLK, [REG, ...]]           ["write_reg", BLK, REG, value, verify]
    ["write_fields", BLK, REG, {F: v}, verify]  ["pulse", BLK, REG, FIELD]
    ["dump", off, n, verify, chunk]          -> {"n", "crc32"}
    ["link_check", n]
    ["drv", BLK, method, args...]            driver methods (one driver per block,
                                              kept over the scenario: shadow state)
    ["switch", sw] ["fault", name, value]    emulator only (skipped in a replay)
Session scenarios (SESSION_SCENARIOS: a Session with an EmulatorOperator whose answers
are recorded as transcript "o" events and replayed by ReplayOperator) also have
    ["run", action, {args}]                  a function of procedure.ACTIONS -> Result
    ["proc", id, {only, stop_on_fail}]       a procedure -> Run
    ["cal"]                                  the calibration values
Results and runs are compared without their time stamps (strip_times).
A failing operation's result is {"error": ExceptionClassName}.
"""
import json
import zlib

from . import blocks, regmap, rxdecode
from .protocol import Link


def crc32_words(words):
    return zlib.crc32(b"".join(w.to_bytes(4, "little") for w in words)) & 0xFFFFFFFF


ERRORS = ("BlockMismatch", "VerifyError", "LinkTimeout", "LinkError", "ReplayMismatch", "TimeoutError",
          "TypeError", "ValueError", "KeyError")


def _err(e):
    for c in type(e).__mro__:
        if c.__name__ in ERRORS:
            return {"error": c.__name__}
    raise e


def _capture_result(words, meta, speed="HS"):
    m = {k: str(v) for k, v in meta.items()}
    if speed == "HS":
        pk = rxdecode.analyse(words, m)
        extra = dict(interleave=rxdecode.interleave(words, m), eye=rxdecode.digital_eye(words, m))
    else:
        pk = rxdecode.analyse_fsls(words, m, speed)
        extra = {}
    out = dict(meta=meta, n=len(words), crc32=crc32_words(words), packets=pk)
    out.update(extra)
    return out


TIME_KEYS = ("t_start", "t_end")


def strip_times(x):
    """a Result / Run dict without its time stamps (they differ on every run)"""
    if isinstance(x, dict):
        return {k: strip_times(v) for k, v in x.items() if k not in TIME_KEYS}
    if isinstance(x, list):
        return [strip_times(v) for v in x]
    return x


class Runner:
    def __init__(self, link, board=None, session=None):
        self.link = link
        self.board = board
        self.session = session
        self.drv = {}

    def driver(self, name):
        if self.session is not None:
            return self.session.driver(name)
        if name not in self.drv:
            self.drv[name] = blocks.DRIVERS[name](self.link)
        return self.drv[name]

    def run(self, ops):
        return [self.op(o) for o in ops]

    def op(self, o):
        try:
            return self._op(o[0], *o[1:])
        except Exception as e:                       # noqa: BLE001 - mapped to a class name
            return _err(e)

    def _op(self, kind, *a):
        L = self.link
        if kind == "identify":
            return L.identify().name
        if kind == "read_id":
            return L.read_id()
        if kind == "resync":
            return L.resync()
        if kind == "select":
            return L.select(regmap.BLOCKS[a[0]])
        if kind == "select_release":
            L.select_release()
            return None
        if kind == "raw":                            # bytes as they are, e.g. a cut frame
            L.t.write(bytes.fromhex(a[0]))
            return None
        if kind == "stats":
            return dict(L.stats)
        if kind == "sleep":
            L.clock.sleep(a[0])
            return None
        if kind == "read_regs":
            return L.read_regs(regmap.BLOCKS[a[0]], a[1])
        if kind == "write_reg":
            L.write_reg(regmap.BLOCKS[a[0]], a[1], a[2], a[3])
            return None
        if kind == "write_fields":
            return L.write_fields(regmap.BLOCKS[a[0]], a[1], a[3], **a[2])
        if kind == "pulse":
            L.pulse(regmap.BLOCKS[a[0]], a[1], a[2])
            return None
        if kind == "dump":
            w = L.dump(a[0], a[1], verify=a[2], chunk=a[3])
            return dict(n=len(w), crc32=crc32_words(w))
        if kind == "link_check":
            return L.link_check(a[0])
        if kind == "switch":
            if self.board is not None:
                self.board.set_switches(a[0])
            return None
        if kind == "fault":
            if self.board is not None:
                v = a[1]
                setattr(self.board.faults, a[0], list(v) if isinstance(v, list) else v)
            return None
        if kind == "drv":
            return self._drv(a[0], a[1], *a[2:])
        if kind == "run":
            from . import procedure
            from .results import _jsonable
            res = procedure.ACTIONS[a[0]](self.session, **(a[1] if len(a) > 1 else {}))
            return strip_times(_jsonable(res.to_dict()))
        if kind == "proc":
            from .procedure import Runner as ProcRunner
            opts = a[1] if len(a) > 1 else {}
            run = ProcRunner(self.session).run(a[0], only=opts.get("only"), stop_on_fail=opts.get("stop_on_fail", False))
            return strip_times(json.loads(json.dumps(run.to_dict())))
        if kind == "cal":
            return self.session.cal.as_dict()
        raise ValueError("unknown op %s" % kind)

    def _drv(self, blk, m, *a):
        d = self.driver(blk)
        if m == "read":
            return d.read(*a[0]) if a else d.read()
        if m == "get":
            return d.get(a[0])
        if m == "field":
            return d.field(a[0], a[1], *a[2:])
        if m == "write":
            d.write(a[0], a[1], *a[2:])
            return None
        if m == "set":
            d.set(verify=a[1] if len(a) > 1 else False, **a[0])
            return None
        if m == "pulse":
            d.pulse(a[0], a[1])
            return None
        if m == "decode":
            return d.decode(*a)
        if m in ("status", "summary"):
            return getattr(d, m)()
        if m == "shadow":
            return {k: v[0] for k, v in sorted(d.shadow.items())}
        # block-specific
        if m == "load_buffer":
            d.load_buffer(bytes.fromhex(a[0]))
            return None
        if m == "capture":
            words, meta = d.capture(*a[:2], **(a[2] if len(a) > 2 else {}))
            speed = (a[3] if len(a) > 3 else "HS")
            return _capture_result(words, meta, speed)
        if m == "counters" and blk == "CDR":
            return d.counters(*a)
        if m == "ber":
            return list(d.ber(*a))
        r = getattr(d, m)(*a)
        if isinstance(r, tuple):
            r = list(r)
        return r


# ====================================================================== scenarios
def _sw(n):
    return [["switch", n], ["sleep", 0.002]]


SCENARIOS = {
    "protocol": dict(sw=3, ops=[
        ["identify"], ["read_id"],
        ["read_regs", "CDR", ["ID", "CTRL", "DACA", "FCNT", "STATUS"]],
        ["write_reg", "CDR", "DACA", 2650, True],
        ["write_reg", "CDR", "TXLEN", 0, True],                     # zero_reads_as
        ["write_fields", "CDR", "CTRL", {"CDR_EN": 1, "CSRC": "DAC_B"}, True],
        ["read_regs", "CDR", ["CTRL", "DACA", "DACB", "TXLEN"]],
        ["pulse", "CDR", "CTRL", "CLR"],
        ["write_reg", "CDR", "STATUS", 1, False],                   # read-only: ValueError
        ["write_fields", "CDR", "CTRL", {"CSRC": "NOPE"}, False],   # KeyError
        ["link_check", 300],
        ["fault", "drop_replies", 1], ["read_regs", "CDR", ["DACA"]],          # timeout -> resync -> retry
        ["fault", "garbage", [0xAA]], ["read_regs", "CDR", ["CTRL", "IDLY"]],  # garbled guard -> retry
        ["fault", "mute_until", 0.5], ["read_id"], ["sleep", 0.5], ["resync"],
        ["fault", "random_writes", 2], ["read_regs", "CDR", ["CTRL", "TXMODE", "TXLEN", "TXGAP", "IDLY"]],
        *_sw(0), ["read_regs", "CDR", ["CTRL"]],                   # switches flipped: BlockMismatch
        ["identify"], ["read_regs", "TX", ["ID", "CTRL", "LEN", "GAP"]],
        ["read_regs", "TX", ["CTRL"]],
        *_sw(1), ["identify"],
        ["drv", "RX", "pulse", "TRIG", "ARM"],                      # IMMEDIATE: triggers at once
        ["dump", 0, 2048, True, 512],
        ["fault", "dump_drop_at", 100], ["dump", 0, 1024, False, 1024],      # short chunk re-read
        ["fault", "dump_drop_at", 7], ["dump", 0, 1024, True, 256],          # verified dump
        ["stats"],
    ]),
    "fw_select": dict(sw=0, ops=[
        ["select", "CDR"], ["read_regs", "CDR", ["ID", "CTRL"]], ["select", "RX"],
        ["raw", "57 05 53 57 06 53"], ["read_regs", "RX", ["TAP_M", "TAP_S"]],     # 53h as data
        ["raw", "57 53 A5 32"], ["identify"],                      # select bytes inside a W frame
        ["raw", "57 05"], ["sleep", 0.02], ["identify"], ["read_regs", "RX", ["TAP_M"]],   # cut frame
        ["raw", "53 A5"], ["sleep", 0.02], ["raw", "32"], ["identify"],
        ["drv", "RX", "pulse", "TRIG", "ARM"],
        ["dump", 0, 2048, True, 512], ["read_regs", "RX", ["FEAT", "DUMP_CRC"]],
        ["fault", "dump_drop_at", 7], ["dump", 0, 1024, True, 256],
        ["select_release"], ["sleep", 0.002], ["identify"],
        ["select", "PLL"], *_sw(3), ["identify"],                  # switches moved: override over
        ["fault", "old_fw", True], ["select", "RX"], ["identify"],
        *_sw(1), ["identify"], ["dump", 0, 512, True, 256], ["read_regs", "RX", ["FEAT", "DUMP_CRC"]],
        ["stats"],
    ]),
    "tx": dict(sw=0, ops=[
        ["drv", "TX", "summary"],
        ["drv", "TX", "preset", "hs_test_packet"],
        ["sleep", 0.01], ["drv", "TX", "summary"], ["drv", "TX", "line_state"],
        ["drv", "TX", "set_amp", 11], ["drv", "TX", "dac_override", 300], ["drv", "TX", "summary"],
        ["drv", "TX", "dac_override", None],
        ["drv", "TX", "load_buffer", "a5f123"],
        ["drv", "TX", "preset", "fs_user"], ["sleep", 0.003], ["drv", "TX", "status"],
        ["drv", "TX", "preset", "chirp_k"], ["sleep", 0.003], ["drv", "TX", "line_state"],
        ["drv", "TX", "start", "PRBS7", "HS", True, 40, 100],
        ["drv", "TX", "field", "CTRL", "GO"], ["drv", "TX", "stop"], ["drv", "TX", "idle"],
        ["drv", "TX", "preset", "off"], ["drv", "TX", "read"], ["drv", "TX", "shadow"],
        ["drv", "TX", "preset", "nope"],
    ]),
    "rx": dict(sw=0, ops=[
        ["drv", "TX", "preset", "hs_test_packet"],
        *_sw(1),
        ["drv", "RX", "set", {"CTRL": {"RX_EN": 1}}],
        ["drv", "RX", "summary"], ["drv", "RX", "trips_mv"],
        ["drv", "RX", "set_thresholds", 1500, 1300],
        ["sleep", 0.01], ["drv", "RX", "counters"],
        ["drv", "RX", "capture", "SQUELCH_FALL", 64],
        ["drv", "RX", "write", "TAP_S", 3, True],
        ["drv", "RX", "capture", "RX_OUT_EDGE", 100],
        ["drv", "RX", "capture", "IMMEDIATE", 0, {"verify": False}],
        ["drv", "RX", "set_thresholds", 4000, 4000], ["sleep", 0.01], ["drv", "RX", "counters"],
        *_sw(0), ["drv", "TX", "stop"], *_sw(1),
        ["drv", "RX", "capture", "SQUELCH_FALL", 64, {"timeout": 0.05}],            # TX stopped: no trigger
        ["drv", "RX", "summary"],
        *_sw(0), ["drv", "TX", "preset", "fs_user"], *_sw(1),
        ["drv", "RX", "set_thresholds", 1500, 1300],
        ["drv", "RX", "capture", "RX_OUT_EDGE", 64, {}, "FS"],
        *_sw(0), ["drv", "TX", "preset", "ls_user"], *_sw(1),
        ["drv", "RX", "capture", "RX_OUT_EDGE", 64, {}, "LS"],
    ]),
    "pll": dict(sw=2, ops=[
        ["drv", "PLL", "summary"],
        ["drv", "PLL", "enable", True], ["sleep", 0.001], ["drv", "PLL", "summary"],
        ["drv", "PLL", "f_bit", 26e6, True], ["drv", "PLL", "vtune_v"],
        ["drv", "PLL", "lock_cycle"],
        ["drv", "PLL", "set_refsel", "REF_26M"], ["sleep", 0.001], ["drv", "PLL", "status"],
        ["drv", "PLL", "set_refsel", "REF_26M", True], ["drv", "PLL", "set", {"CTRL": {"REFSRC": "SMA"}}],
        ["sleep", 0.001], ["drv", "PLL", "summary"],
        ["drv", "PLL", "set_open_loop", True, 3300], ["sleep", 0.001], ["drv", "PLL", "f_bit", 26e6, True],
        ["drv", "PLL", "set_open_loop", False], ["drv", "PLL", "lol_clear"], ["drv", "PLL", "status"],
    ]),
    "cdr": dict(sw=3, ops=[
        ["drv", "CDR", "summary"],
        ["drv", "CDR", "enable", True], ["drv", "CDR", "freq_hz"], ["drv", "CDR", "ppm"],
        ["drv", "CDR", "set_coarse_source", "dac"], ["drv", "CDR", "set_coarse", 3120],
        ["drv", "CDR", "set_va", 2620], ["drv", "CDR", "ppm"],
        ["drv", "CDR", "set_data_source", "fpga"], ["drv", "CDR", "set_txmode", "HS_PACKETS", 32, 63],
        ["drv", "CDR", "clear"], ["sleep", 0.02], ["drv", "CDR", "counters"],
        ["drv", "CDR", "set_txmode", "PRBS7"], ["drv", "CDR", "clear"],
        ["drv", "CDR", "set_idly", 10], ["sleep", 0.01], ["drv", "CDR", "counters"],
        ["drv", "CDR", "set_idly", 19], ["drv", "CDR", "clear"], ["sleep", 0.01], ["drv", "CDR", "counters"],
        ["drv", "CDR", "ber", 1000000, 6], ["drv", "CDR", "ber", 0, 0], ["drv", "CDR", "ber", 500, 0],
        ["drv", "CDR", "summary"],
        ["drv", "CDR", "set_coarse_source", "open"], ["drv", "CDR", "freq_hz"],
    ]),
}


# session scenarios: functions, cross-block tests and procedures (the switches are
# flipped by the operator, so no "switch" ops)
SESSION_SCENARIOS = {
    "func_tx": dict(sw=0, ops=[
        ["run", "tx_dac", {"amp": 10}], ["run", "tx_dac", {"code": 300, "expert": True}], ["run", "tx_dac", {}],
        ["run", "tx_dac", {"code": 300}],
        ["run", "tx_amp_steps", {"amps": [6, 8, 10], "dwell": 0.01}],
        ["run", "tx_amp_steps", {"amps": [0, 8, 15], "dwell": 0.01, "what": "v_ctl"}],
        ["run", "tx_preset", {"name": "hs_test_packet"}],
        ["run", "tx_line_check", {}],
        ["proc", "tx_bringup"],
        ["run", "reset_check", {"names": ["TX"]}],
        ["run", "tx_amp_steps", {"nope": 1}],
        ["cal"],
    ]),
    "func_rx": dict(sw=0, ops=[
        ["drv", "TX", "preset", "hs_test_packet"],
        ["run", "rx_counter_rates", {"dwell": 0.05}],
        ["run", "squelch_sweep", {"start": 1000, "stop": 2600, "step": 50, "dwell": 0.01}],
        ["run", "squelch_sweep", {"start": 1000, "stop": 2600, "step": 50, "dwell": 0.01, "amplitude_mV": 140,
                                  "apply": True}],
        ["run", "disc_sweep", {"start": 1000, "stop": 2400, "step": 100, "dwell": 0.01}],
        ["run", "rx_capture_decode", {}],
        ["run", "rx_capture_decode", {"expect": "tx_shadow"}],
        ["run", "rx_tap_sweep", {"taps": [2, 3, 4, 5, 6]}],
        ["run", "rx_en_off", {}],
        ["run", "loopback", {"amps": [6, 8], "taps": [3, 4, 5]}],
        ["run", "squelch_matrix", {"codes": [150, 225], "vsq": [800, 2600, 100], "dwell": 0.01,
                                   "vdisc": [800, 2400, 100]}],
        ["proc", "rx_bringup"],
        ["cal"],
    ]),
    "func_pll": dict(sw=2, ops=[
        ["run", "pll_vco_curve", {"step": 250}],
        ["run", "pll_lock_stats", {"n": 8}],
        ["run", "pll_reference_cases", {}],
        ["run", "pll_phase_stats", {"n": 8}],
        ["run", "pll_stability", {"duration": 2.0, "interval": 0.25}],
        ["proc", "pll_bringup"],
        ["cal"],
    ]),
    "func_cdr": dict(sw=3, ops=[
        ["run", "cdr_freq_cal", {}],
        ["run", "cdr_tuning_curve", {"start": 2000, "stop": 4000, "step": 250}],
        ["run", "cdr_tuning_curve", {"what": "va", "start": 1000, "stop": 4000, "step": 500}],
        ["run", "cdr_packet_test", {"duration": 0.2}],
        ["run", "cdr_ber", {"duration": 1.0}],
        ["run", "cdr_bathtub", {"dwell": 0.05, "taps": list(range(0, 32, 2))}],
        ["run", "tx_rx_cdr", {"duration": 0.2}],
        ["run", "pll_cdr", {}],
        ["proc", "cdr_bringup"],
        ["cal"],
    ]),
    "func_board": dict(sw=0, ops=[
        ["proc", "board_bringup"],
        ["cal"],
    ]),
}


def record_session(name, scen):
    from .emulator import AioBoard
    from .session import EmulatorOperator, RecordingOperator, Session
    from .transport import EmulatorTransport, RecordingTransport
    board = AioBoard(sw=scen["sw"])
    rec = RecordingTransport(EmulatorTransport(board))
    link = Link(rec)
    s = Session(link, RecordingOperator(EmulatorOperator(board), rec), serial="EMU", outdir=None, caldir="")
    results = Runner(link, board, s).run(scen["ops"])
    return {"version": 2, "name": name, "kind": "session", "sw": scen["sw"], "board": {"seed": board.p.seed},
            "ops": scen["ops"], "results": results, "transcript": rec.transcript({"scenario": name})}


# two boards on one cable (bench.Bench): both transcripts on one virtual clock, the
# operator's answers in A's transcript.  Ops: ["cable", Yn, {args}], ["all_idle"],
# ["events"] (interlock), ["cable_info"], ["cal", role]
BENCH_SCENARIOS = {
    "cable": dict(ops=[
        ["cable", "Y4", {"tx": "A", "dwell": 0.02}],
        ["cable", "Y5", {"tx": "A"}],
        ["cable", "Y5", {"tx": "B", "ls": False}],
        ["cable", "Y1", {"tx": "A", "taps": [3, 4, 5], "near_end": False}],
        ["cable", "Y2", {"tx": "B", "gaps": [256, 15], "duration": 0.2}],
        ["cable", "Y3", {"tx": "A", "codes": [300, 450], "vsq": [800, 2600, 100], "dwell": 0.01}],
        ["cable", "Y4", {"tx": "B", "dwell": 0.02}],
        ["cable", "Y6", {"tx": "A"}],
        ["cable", "Y6", {"tx": "B", "speed": "LS"}],
        ["cable", "Y7", {"tx": "A"}],
        ["cable", "Y8", {"tx": "A", "duration": 0.6, "interval": 0.2}],
        ["all_idle"], ["events"], ["cable_info"], ["cal", "A"], ["cal", "B"],
    ]),
}


class BenchRunner:
    def __init__(self, bench):
        self.bench = bench

    def run(self, ops):
        out = []
        for o in ops:
            try:
                out.append(self._op(o[0], *o[1:]))
            except Exception as e:                   # noqa: BLE001
                out.append(_err(e))
        return out

    def _op(self, kind, *a):
        from . import cable
        from .results import _jsonable
        b = self.bench
        if kind == "cable":
            res = cable.TESTS[a[0]][0](b, **(a[1] if len(a) > 1 else {}))
            return strip_times(_jsonable(res.to_dict()))
        if kind == "all_idle":
            b.all_idle()
            return None
        if kind == "events":
            return [[round(t, 9), r, x] for t, r, x in b.events]
        if kind == "cable_info":
            return _jsonable(dict(b.cable))
        if kind == "cal":
            return b[a[0]].cal.as_dict()
        raise ValueError("unknown op %s" % kind)


def _bench(links, op):
    from .bench import Bench
    from .session import Session
    sa = Session(links[0], op, serial="EMU-A", outdir=None, caldir="")
    sb = Session(links[1], op, serial="EMU-B", outdir=None, caldir="")
    return Bench(sa, sb, cable=dict(name="USB-C 1 m", length_m=1.0, loss_db=None))


def record_bench(name, scen):
    from .bench import emulated  # noqa: F401  (same defaults)
    from .emulator import AioBoard, BoardParams, Cable, connect
    from .session import EmulatorOperator, RecordingOperator
    from .transport import EmulatorTransport, RecordingTransport, VirtualClock
    a = AioBoard(name="A", params=BoardParams(seed=1, clk_ppm=12.0))
    b = AioBoard(name="B", params=BoardParams(seed=2, clk_ppm=-25.0))
    connect(a, b, Cable())
    clock = VirtualClock()
    ra = RecordingTransport(EmulatorTransport(a, clock=clock))
    rb = RecordingTransport(EmulatorTransport(b, clock=clock))
    op = RecordingOperator(EmulatorOperator({"A": a, "B": b}), ra)
    bench = _bench([Link(ra), Link(rb)], op)
    results = BenchRunner(bench).run(scen["ops"])
    return {"version": 2, "name": name, "kind": "bench", "boards": {"A": {"seed": 1, "clk_ppm": 12.0},
                                                                     "B": {"seed": 2, "clk_ppm": -25.0}},
            "ops": scen["ops"], "results": results,
            "transcript": {"A": ra.transcript({"scenario": name, "role": "A"}),
                           "B": rb.transcript({"scenario": name, "role": "B"})}}


def replay_bench(g):
    from .session import ReplayOperator
    from .transport import ReplayTransport, VirtualClock
    clock = VirtualClock()
    pa = ReplayTransport(g["transcript"]["A"], clock=clock)
    pb = ReplayTransport(g["transcript"]["B"], clock=clock)
    op = ReplayOperator(pa.answers)
    bench = _bench([Link(pa), Link(pb)], op)
    res = BenchRunner(bench).run(g["ops"])
    return res, g["results"], pa.done and pb.done and op.done


def record(name, scen):
    from .emulator import AioBoard
    from .transport import EmulatorTransport, RecordingTransport
    board = AioBoard(sw=scen["sw"])
    rec = RecordingTransport(EmulatorTransport(board))
    runner = Runner(Link(rec), board)
    results = runner.run(scen["ops"])
    return {"version": 2, "name": name, "sw": scen["sw"], "board": {"seed": board.p.seed},
            "ops": scen["ops"], "results": results, "transcript": rec.transcript({"scenario": name})}


def replay_check(g):
    """run a golden file's ops against its own transcript (the prototype side of the parity)"""
    from .transport import ReplayTransport
    if g.get("kind") == "bench":
        return replay_bench(g)
    rp = ReplayTransport(g["transcript"])
    if g.get("kind") == "session":
        from .session import ReplayOperator, Session
        op = ReplayOperator(rp.answers)
        link = Link(rp)
        s = Session(link, op, serial="EMU", outdir=None, caldir="")
        res = Runner(link, None, s).run(g["ops"])
        return res, g["results"], rp.done and op.done
    res = Runner(Link(rp)).run([o for o in g["ops"] if o[0] not in ("switch", "fault")])
    want = [r for o, r in zip(g["ops"], g["results"]) if o[0] not in ("switch", "fault")]
    return res, want, rp.done

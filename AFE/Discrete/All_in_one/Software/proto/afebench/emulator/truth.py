"""afebench.emulator.truth - answers to the [M] readings for unattended emulator runs

default_truth(board) maps measurement keys to values (or callables reading the
emulated board): nominal values of the board docs where the emulator has no
model, the emulated line where it has one.  CONFIRM_HOOKS turn operator actions
("Fit R134 / R135 ...") into changes of the emulated board.
"""


def default_truth(board):
    tx = board.blocks["TX"].model
    return {
        "line.hs_amplitude": lambda: board.line.hs_amplitude_mv(board),
        "line.amplitude": lambda: board.line.amplitude_mv(board),          # at this board, any speed
        "tx.amplitude": lambda: board.line.hs_amplitude_mv(board),
        "tx.v_ctl": lambda: tx.dac_code * 0.5,
        "tx.bias.v_rs": 284.0,
        "usb.hs.vhsoh": lambda: board.line.hs_amplitude_mv(board),
        "usb.hs.vhsol": 0.0,
        "tx.hs.drv_dis": 0.0,
        "usb.hs.thsr": 560.0,
        "usb.hs.thsf": 560.0,
        "tx.chirp.dm": 800.0,
        "usb.hs.vchirpk": -800.0,
        "usb.fs.tfr": 11.5,
        "usb.fs.tff": 11.7,
        "usb.fs.tfrfm": 98.0,
        "tx.fsls.vcrs": 1.65,
        "usb.ls.tlr": 120.0,
        "usb.ls.tlf": 125.0,
        "usb.ls.tlrfm": 96.0,
        "tx.term.dp_pullup": 3.3,
        "usb.rpd": 15.0,
        "rx.bias.v_eth": 1.18,
        "rx.bias.ep_em": 0.75,
        "rx.dac.v_sq_reset": lambda: board.blocks["RX"].regs.get("DAC_SQ") / 1000.0,
        "rx.dac.v_disc_reset": lambda: board.blocks["RX"].regs.get("DAC_DC") / 1000.0,
        "pll.rail.v5a": 5.02,
        "pll.rail.vp": 4.5,
        "pll.spur.ref": -80.0,
        "pll.pn.100k": -118.0,
        "cdr.rail.v5a": 5.02,
        "cdr.supply.i_ecl": 0.45,
    }


def _dm_pullup(on):
    def f(board):
        board.line.dm_pullup = on
    return f


def _host_load(on):
    def f(board):
        board.p.host_load = on
    return f


CONFIRM_HOOKS = [
    ("Fit R134 / R135", _host_load(True)),
    ("Remove R134 / R135", _host_load(False)),
    ("Fit the 1.5 k D- pull-up", _dm_pullup(True)),
    ("Remove the 1.5 k D- pull-up", _dm_pullup(False)),
]

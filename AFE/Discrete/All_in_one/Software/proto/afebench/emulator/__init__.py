"""afebench.emulator - emulated all-in-one board(s) for development without hardware

AioBoard (board.py): the four block controllers' UART register files
(regfile.py, faithful to the RTL as checked by check_regmap.py), the SW1:SW0
block select, a shared line, behaviour models (models.py), fault injection.
"""
from .board import AioBoard, BoardParams, Cable, Faults, Line, SETTLE_S, connect  # noqa: F401

# AFE Test Bench

Test software for the discrete all-in-one AFE boards (TX, RX, PLL and CDR blocks on one FPGA carrier). One PC drives up to two boards, **A** and **B**, each through its own serial adapter.

## Contents

- [Connecting a board](connect): serial port, emulator, the block switches SW1:SW0
- [Windows](windows): dashboard, block windows, register console, session log, capture viewer
- [Procedures](procedures): the bring-up step lists (T9, X11, P10, D11, X-5) and the procedure runner
- [Reports](reports): printable HTML reports of results, runs and the two-board test
- [Calibration database](calibration): stored calibration values per board and how they are applied
- [Two-board tests](cable): Y1 - Y9 over the USB-C cable
- [Language and number format](language)

## Keys

- **F1**: this page.
- **Ctrl+F4**: closes the active window (the groups are minimised). **Shift+F4**: tile. **Shift+F5**: cascade.
- Double-click a desktop icon to open its window.

The full specification is `SOFTWARE_PLAN.md` beside the program sources.

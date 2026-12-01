# Windows

- **Status Dashboard**: link state, round-trip time and error counters of each board, the LEDs LD0 - LD7, the link check and **Identify** (the TX LED LD1 of that board blinks).
- **Block windows** (TX, RX, PLL, CDR): the controls and live status of one block. Values of a block that the switches do not select are shown greyed with their age.
- **Functions**: every measurement of the block, with its parameters. A result opens in a result window (verdicts, derived values, notes, data, plot).
- **Register Console** (expert): registers by field (R1, R2), the raw terminal (R3), the watch list (R4) and reset values (R5). Raw terminal commands bypass the drivers.
- **Session Log**: every transaction on the link, with a filter and export.
- **Capture viewer**: RX captures (X4 - X7, X12): waveform, decoded packets, digital eye.
- **Packet editor** (T2): a user packet with CRC for the TX buffer.
- **Calibration**: the [calibration database](calibration) of the board.
- **Procedures**: the [procedure runner](procedures).

**Window** menu: Cascade, Tile, Arrange Icons. **Options**: skin, scale, [language](language), verified writes (read back after every write).

See also: [Contents](index).

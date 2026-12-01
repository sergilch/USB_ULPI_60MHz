# Connecting a board

**File > Connect board A...** (or B) opens the connection dialog.

- **Serial port**: the CH340 / FTDI adapter on PMOD JA, 921600 Bd 8N1 (115200 for the TX board). Set the adapter to 3.3 V I/O and leave its VCC unconnected.
- **Emulator**: a built-in board model for trying the software without hardware. **Clock ppm** and **seed** change its behaviour.
- **Board serial** (C10): the label of the board. Results, runs and the [calibration database](calibration) are filed under it.

With an FTDI adapter, set its latency timer to 1 ms (Device Manager, port, Port Settings, Advanced); the default 16 ms makes every read take about 16 ms. The link check after connecting shows the round-trip time.

## Block select

The board talks to one block at a time. The switches **SW1:SW0** select it:

- 00: TX
- 01: RX
- 10: PLL
- 11: CDR

When a function needs another block, the program asks you to set the switches and waits until the block ID (register 00h) changes. With the emulator, **Flip switches** in that prompt does it for you.

## Link problems

On a timeout the program resynchronizes and retries. When the link is lost, the windows keep the last known values and the program reconnects; the dashboard shows the counters (timeouts, resyncs, retries).

See also: [Windows](windows), [Contents](index).

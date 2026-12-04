# AFE Test Bench: PC software for the all-in-one discrete AFE board, development plan

Status: **rev 0.6 (2026-11-30)**. S0 (register maps, limits), S1 (Python transport, protocol, drivers, emulator, CLI), S2 (functions, cross-block tests, procedures, results), S2b (two boards, cable tests) and FW-6 are done; everything else is open. Progress is tracked in the phase table (section 11). The decisions of section 13 are confirmed.

The software tests the discrete USB 2.0 AFE board (`../README.md`), which has four blocks: TX, RX, PLL and CDR. Each board sits on a ZedBoard, and the PC reaches each ZedBoard through its own COM port (a CH340 USB-UART adapter on PMOD JA).

The bench has **two setups** (board A and board B, each an AFE board on its own ZedBoard). Their USB-C receptacles are linked by a USB-C ↔ USB-C cable, and one PC controls both (section 1.3). A Tektronix TDS7404 oscilloscope is added for eye diagrams (section 3.10).

- **Target:** Windows 10/11 x64, C++20, Microsoft Visual Studio 2022.
- **UI:** a Windows 3.11-style skin (section 6).
- **Localization:** multiple languages (section 7).
- **Prototype:** Python, the language of the existing host scripts. It is ported to C++ afterwards (section 9).

Working title: **AFE Test Bench** (`afebench.exe`).

---

## 1 What the hardware gives the software

These are the facts the software is built on. Sources: `../README.md`, `../fpga/rtl/aio_glue.v`, and the register maps in the headers of `tx_ctrl.v`, `rx_ctrl.v`, `pll_ctrl.v` and `cdr_ctrl.v` (`../../{Transmitter,Receiver,PLL,CDR}/fpga/rtl/`).

### 1.1 Link

| Item | Value |
|---|---|
| Physical link | One **CH340** USB-UART adapter per ZedBoard on PMOD JA, wired as the PmodUSBUART the XDC was written for (section 1.3). It appears on Windows as a virtual COM port (WCH CH341SER driver, VID 1A86h, PID 7523h). |
| Serial format | 921600 Bd, 8N1, no flow control. The stand-alone TX board defaults to 115200. |
| Write | `57h addr data`. No reply and no acknowledge. |
| Read | `52h addr` → 1 byte |
| Dump (RX only) | `44h off_l off_h n_l n_h` → n × 4 bytes, little endian |
| Block select | **Hardware switches SW1:SW0**: 00 TX, 01 RX, 10 PLL, 11 CDR. The selection takes effect after the switches and both UART lines have been quiet for about 1.1 ms. |
| Block identity | Register 00h returns `T` (54h), `R` (52h), `P` (50h) or `C` (43h). |
| Bytes outside a frame | Ignored by the FPGA (state 0 accepts only W/R/D). |

Consequences that the protocol layer must handle (section 4.2):

1. **Block changes.** With FW-1 (done, next bitstream) the PC selects the block itself. With an older bitstream, tests that use several blocks need a guided "flip the switches" step; the software detects which one it has.
2. **Writes are not acknowledged.** Writable registers are verified by reading them back. Write-only and action bits cannot be verified this way.
3. **Read requests can be pipelined.** One reply takes 10 bit times and the next request takes 20, so the FPGA's single-pulse `tx_go` never collides (`rx_ctrl.v`). Batching makes polling fast despite the USB latency of the adapter (a few ms per USB transfer; unlike FTDI, the CH340 has no adjustable latency timer, so batching is the only lever).
4. **While a dump is running (`d_busy`), the FPGA drops incoming bytes.** Nothing may be sent after a `D` until all 4·n bytes have arrived.
5. **Multi-byte read-only values are latched when the low byte is read.** In `rx_ctrl` the latch register (`hold`) is shared by several registers. The bytes of one value must therefore be read low byte first and consecutively, with no read of another multi-byte value in between.
6. **Pulse bits** act once when written 1 and are not stored. They must be cleared in every read-modify-write: PLL CTRL[5] `LOL_CLR`, CDR CTRL[7] `CLR`, RX TRIG[7] `ARM`. Write-only registers: TX 08h `BUF_DATA`, PLL 09h `PROG`. TX CTRL[0] `GO` is a stored level: a rising edge starts the sequencer, so a read-modify-write that keeps it at 1 is harmless, and a restart needs 0 then 1.
7. **TX decodes only `addr[3:0]`.** Addresses 10h–FFh alias 00h–0Fh (a write to 11h writes CTRL). The software never sends a TX address above 0Fh.
8. **When a multi-byte DAC value takes effect** (`commit` in the register map): RX DAC_SQ / DAC_DC, PLL DAC and CDR DACA / DACB update the DAC only when the high byte is written. The TX DAC override updates on **every** byte, so a change passes through a mixed old/new code for one SPI frame (about 2 µs). The driver writes the low byte first. To change the TX override code, it writes the high byte with OVR_EN = 0 (the DAC falls back to the TX_AMP code), then the low byte, then the high byte with OVR_EN = 1, so the only intermediate value is the nominal TX_AMP code.

Items 6–8 were found by the S0 register-map check, which drives the real controllers (section 5.1).

### 1.2 Blocks and their registers (summary)

| Block | Controls | Measurements |
|---|---|---|
| **TX** (`T`) | speed HS/FS/LS/FS-rate; pattern (Test_Packet, 64-byte user buffer, Test_J, Test_K, chirp K, PRBS7); go / repeat; LEN; GAP; sync_dis; drv_dis (idle clamp); iso_en; TX_LEAD / TX_LAG; TX_AMP (0–15, 2.5 %/step); DAC override (12 bit, 0.5 mV/LSB); TERM: DP pull-up, HS_TERM_EN (the board's **only** HS termination), PD_EN0/1, FS_SUSPND, FS_RX_EN | STATUS: seq_busy, tx_active, MMCM lock, RXRCV, RXDP, RXDM, VBUS_DET, dac_busy; PKT_CNT |
| **RX** (`R`) | RX_EN; LED; trigger (immediate / SQUELCH_A fall / DISC_A rise / RX_OUT edge) + arm; pre-trigger; IDELAY TAP_M / TAP_S; V_SQ and V_DISC DACs (1 mV/LSB). CTRL[1] has no pin on this board. | STATUS: lock, idelay_rdy, armed, done, VBUS_DET, SQUELCH_A, DISC_A; TRIG_ADDR; SQ_CNT; DC_CNT; capture buffer 2^13 words (8192 × 32 bit = 4 samples/HS bit + squelch + disconnect at 960 MS/s, about 8.5 µs) |
| **PLL** (`P`) | PLL_EN; OPEN_LOOP; REFSRC (24 MHz, 19.2 MHz, SMA); LED; LOL_CLR; REFSEL + REAL26; MUXSEL; R / N / CPI + PROG (ADF4002); open-loop VTUNE DAC | STATUS: lock, lol, refsel_err, MUXOUT, adf_busy, phase valid, clk alive; VTUNE ADC; FCNT (→ f_bit); T_LOCK; T_DLD; PHASE; PH_ERR; FB_DIV |
| **CDR** (`C`) | CDR_EN; FF_SET; data source (SMA / FPGA pattern / **RX loop D2**, CTRL[6]); coarse source (open / external = PLL on board / DAC B); VCO_OFF; CLR; pattern generator (idle, HS packets, PRBS7, clock); TXLEN; TXGAP; IDELAY; DAC A (V_A); DAC B (coarse) | STATUS: lock, rx_alive, idelay_rdy, prbs_sync, tx_busy, snap valid; CDR_CH_OUT ADC; FCNT (→ f(CLK_RX), ppm); TXPKT; RXPKT; RXOK; LOSTS / LOSTMAX / LOSTMIN (SYNC bits lost); PBITS; PERR (BER) |

On-board signal paths the software can exercise:

- TX driver → USB-C line → RX taps → RX capture (FPGA);
- the same line → RX → NB6L14 → CDR input D2;
- PLL → CDR coarse input;
- CDR pattern generator → CDR (DPAT loop).

Measurements that need **external instruments** cannot be read over the COM port:

- HS eye and edge times;
- FS/LS edges and VCRS;
- phase noise and spurs;
- rail voltages.

The software supports them as guided manual-entry steps (section 3.8). The oscilloscope gets its own module (section 3.10); other instruments come in a later phase.

### 1.3 Bench setup: two boards, CH340 adapters, USB-C cable

```
                 ┌──────────── PC (Windows 10/11 x64) ────────────┐
                 │ AFE Test Bench   COMa (CH340)   COMb (CH340)     │
                 │                  LAN/USB: oscilloscope (SCPI)    │
                 └───────┬──────────────────┬──────────────┬───────┘
                         │ USB              │ USB          │
              CH340 ─ JA │       CH340 ─ JA │              │
   ┌─────────────────────┴──┐  ┌────────────┴───────────┐  │
   │ ZedBoard A + AFE board A│  │ ZedBoard B + AFE board B│  │
   │ SW1:SW0 (block select)  │  │ SW1:SW0                 │  │
   │ USB-C J102 ─────────────┼──┼─ USB-C J102             │  │
   └─────────────────────────┘  └─────────────────────────┘  │
           cable: USB-C ↔ USB-C (D+/D−, GND)     probe/fixture ┘
```

**CH340 wiring to PMOD JA** (per `../fpga/constraints/aio_zedboard.xdc`):

| PMOD JA pin | FPGA port | CH340 adapter pin |
|---|---|---|
| JA2 (AA11) | `uart_txd` (FPGA output) | RXD |
| JA3 (Y10) | `uart_rxd` (FPGA input) | TXD |
| JA5 or JA11 | GND | GND |
| JA6 / JA12 (3.3 V) | — | **do not connect** (the adapter is powered from USB) |

- **The adapter's I/O level must be 3.3 V.** Bank 13 is LVCMOS33. Many CH340 modules have a 5 V / 3.3 V jumper and ship set to 5 V; a 5 V TXD into JA3 exceeds the Zynq's I/O limit. Check the level with a meter before connecting.
- **`uart_rxd` pull-up (FW-6, done).** Without a pull-up, JA3 floats when the adapter is unplugged or unpowered; the FPGA could then decode noise as `W` frames (random register writes) and hold off the block select, which waits for idle lines. `gen_xdc.py` now sets `PULLUP true` on `uart_rxd`. **It takes effect with the next bitstream build**; with an older bitstream, keep the adapter plugged in whenever the FPGA is configured. After every reconnect the software still compares the registers with its shadow state (C12).
- **Baud rate:** the CH340 supports 921600 Bd. The FPGA divider (60 MHz / 65 = 923 kBd, +0.16 %) is well within the tolerance.
- **No serial number.** CH340 adapters have no USB serial number, so the software cannot tell the two adapters apart by their descriptors. It remembers each adapter by its USB port location (SetupAPI location path) and confirms the board with an identify step (C11).
- **The CH340 has small buffers and no flow control towards the FPGA.** The 32 KB RX dump at full rate is the most demanding transfer. S3 verifies it, and the protocol dumps in chunks that can be repeated (section 4.2).

**The USB-C cable between the boards:**

- Both boards are sinks: CC1 and CC2 have 5.1 kΩ Rd to GND (R132, R133), and neither board supplies VBUS. The cable therefore only connects D+, D− and GND. VBUS_DET reads 0 on both boards in this setup, and the software does not treat that as a fault.
- Use a passive USB 2.0 C-to-C cable (about 1 m, certified). A full-featured or e-marked cable also works, because D+/D− are passive wires in every C cable; but a 2 m cable adds loss that has to be noted in the results.
- **HS termination:** with board A transmitting and both boards' HS_TERM_EN on, the line is terminated at both ends (45 Ω + 45 Ω), as on a real HS link. The DNP host-load resistors R134 / R135 are no longer needed for the 400 mV level.
- **Only one talker.** Both boards' TX drivers are on the same wires. The software interlocks the two TX blocks: before one board starts HS or FS transmission, the other board's TX is set idle (`go` = 0, `rpt` = 0, `drv_dis` = 1), if needed through a guided switch to its TX block.
- **Two independent clocks.** Each ZedBoard has its own oscillator, so data from board A arrives at board B with a real frequency offset (tens of ppm). That makes the CDR tests across the cable more realistic than the on-board DPAT loop.
- **Fewer switch changes.** In the cross-board tests, board A often stays on TX (SW = 00) and board B on RX (01) or CDR (11) for the whole test, so FW-1 is less urgent than with one board.

---

## 2 Goals and non-goals

**Goals**

- G1: One program for the whole bring-up and characterization flow of `../../*/doc/*_board.md` section 10, on the all-in-one board. The four separate block boards also work, because they use the same protocol and IDs.
- G2: Automated sweeps and statistics (tuning curves, lock times, BER, bathtub, squelch / disconnect calibration), with plots, CSV export and a test report.
- G3: Guided procedures that mix automatic steps and manual measurement steps, with limits taken from the USB 2.0 specification and the board docs, and a pass/fail verdict.
- G4: A per-board calibration database (V_SQ / V_DISC scale, CDR V_A, the TX VCRS trim record, notes).
- G5: Expert access: register console with bit-field decoding, raw W/R/D terminal, transaction log.
- G6: Windows 3.11-style look; switching language at run time.
- G7: Development and CI without hardware, through a board emulator.
- G8: Two boards at once from one PC (board A, board B), with tests across the USB-C cable (section 3.9).
- G9: Eye diagrams and edge measurements from an oscilloscope: acquired over SCPI or imported from waveform files, with USB 2.0 mask tests (section 3.10).

**Non-goals (version 1)**

- No FPGA bitstream loading (Vivado / JTAG stays a separate step, also for two ZedBoards); the software only checks that the bitstream answers.
- No USB protocol stack and no enumeration tests. Those belong to the PHY RTL, not to this AFE board.
- No instrument control other than the oscilloscope (DMM, counter and generator: phase S9).

---

## 3 Functions of the software

The functions are grouped by block. **[A]** marks an automatic function and **[M]** a guided manual-measurement step. Each function names the registers it uses.

### 3.1 Connection and general

| # | Function |
|---|---|
| C1 | Enumerate COM ports with their friendly names and USB location paths (SetupAPI); recognise CH340 (VID 1A86h) and FTDI (VID 0403h) adapters; choose the baud rate (921600 default, 115200 for the separate TX board). |
| C2 | Open / close the port, reconnect automatically after the cable is unplugged, show the link state in the status bar. |
| C3 | **Block detection.** Read 00h and show the active block (T/R/P/C) and the matching SW1:SW0 position. Poll it, so a switch change shows up within about 0.2 s. |
| C4 | **Guided block switch.** When a function needs another block, a dialog says "Set SW1:SW0 = 10 (PLL)". It waits until 00h reads the expected letter, with Cancel. When FW-1 (section 10) is present, the switch happens automatically. |
| C5 | **Shadow state per block.** The last known register values of all four blocks are kept while another block is selected. The block windows then show them, greyed and marked "not selected; values as of hh:mm:ss". |
| C6 | Status dashboard: the carrier LEDs LD0–LD7, reconstructed from the status registers (MMCM lock, TX active, RX squelch, PLL lock, CDR alive / OK), with the poll rate and link statistics (bytes, retries, timeouts). |
| C7 | Link check at connect: measure the round-trip time of a single read and of a 64-read batch, run a 1000-read loop for errors, and size the poll batches from the result. For an FTDI adapter, also show the latency-timer setting with a hint to set it to 1 ms. |
| C8 | Settings profiles: save / load the full writable register set of one or all blocks (`*.afeprofile`, JSON). Apply with read-back verification and a diff view. |
| C9 | Session log: every transaction with a time stamp, block, direction and decoded meaning. It can be filtered and exported as text. |
| C10 | Board identity: the user enters or selects the board serial number. Results and calibration are stored per board. FW-4 would read it from the FRU EEPROM. |
| C11 | **Two connections.** Each COM port is assigned the role "board A" or "board B" and its board serial number. The assignment is remembered by USB location path; the software warns if it has changed (an adapter moved to another USB port). **Identify:** the software toggles a carrier LED on the chosen board (for example LD3 by PLL_EN, or LD1 by a TX burst with `drv_dis` = 1 so the line stays idle; the LED per block is fixed in S3), and the user confirms which board blinks. Every window title, log line and result carries the board role. |
| C12 | Register integrity check after every (re)connect: read all RW registers and compare them with the shadow state; report any differences (a floating `uart_rxd` while the adapter was out can change registers, section 1.3). |

### 3.2 Register console (expert)

| # | Function |
|---|---|
| R1 | Register map browser for the active block. Every register is split into bit fields with names, reset values, access (RO / RW / WO / action), units and converted values (for example DAC code ↔ mV, FCNT ↔ MHz). The data comes from the register-map file (section 5.1). |
| R2 | Edit a field or the raw byte; reading back after a write is optional. Action bits are pulse buttons, never checkboxes. |
| R3 | Raw terminal: type `W 0D 02`, `R 0E`, `D 0 0 100` (the notation of the board docs); the reply is shown in hex. |
| R4 | Register watch list with periodic polling and change highlighting. |
| R5 | "Reset values" check: compare every RW register with its documented reset value (useful right after the bitstream is loaded). |

### 3.3 TX block

| # | Function | Registers |
|---|---|---|
| T1 | Transmit control: speed (HS / FS / LS / FS-rate); pattern; single shot / repeat / stop; LEN and GAP shown in bytes / µs and ticks; sync_dis; drv_dis; iso_en | 01h–06h |
| T2 | **Packet editor** for the 64-byte user buffer: PID picker; fields for tokens (address, endpoint, frame number) and data; automatic CRC5 / CRC16 (the buffer is sent verbatim, so the PC must add PID and CRC); templates (SOF, IN, OUT, SETUP + DATA0, ACK, NAK, STALL); hex view. The buffer cannot be read back, so the software keeps a shadow copy. | 07h, 08h |
| T3 | Amplitude trim: TX_AMP 0–15, shown as V_CTL (mV) and the nominal amplitude in %. DAC override with mV display, clamped by default to the range TX_AMP covers (codes 960–1410); expert mode unlocks the full range. | 0Ah–0Ch |
| T4 | Timing trim TX_LEAD / TX_LAG, shown in bit times | 09h |
| T5 | Terminations: DP pull-up, HS_TERM_EN, PD_EN0, PD_EN1, FS_SUSPND (marked "no effect"), FS_RX_EN; a diagram of the line with the active pulls drawn | 0Dh |
| T6 | Line monitor: RXDP / RXDM / RXRCV decoded as J / K / SE0 / SE1, VBUS_DET, tx_active, PKT_CNT plus packets/s | 0Eh, 0Fh |
| T7 | **Presets** (one click): HS Test_J, HS Test_K, HS Test_Packet loop, chirp K 1 ms (pull-up on, termination off, LEN 60000), FS user packet, LS user packet, SE0 / idle, everything off | — |
| T8 | TX_AMP step helper [A/M]: steps TX_AMP through a list with a dwell time, or one step per "Next", for scope measurements or the RX calibration (X2) | 0Ah |
| T9 | Procedure **TX bring-up** (tx_board.md §10, steps 3–9): ID / lock [A]; V_CTL table 0–15 [M: DMM]; HS static J/K levels [M]; drv_dis ≤ 10 mV [M]; HS eye against template 1 [M]; chirp [M]; FS/LS edges, matching and VCRS with the D10 trim record [M]; terminations [M]; receiver check through STATUS [A] | |

### 3.4 RX block

| # | Function | Registers |
|---|---|---|
| X1 | Control: RX_EN, LED. HS termination: a link to the TX window, because TX TERM[1] is the board's termination and RX CTRL[1] has no pin here. | 01h |
| X2 | Thresholds: V_SQ and V_DISC in mV, plus the estimated trip in mV from the board's calibration factor (default: simulated ratios 0.093 and about 0.475) | 07h–0Ah |
| X3 | IDELAY taps TAP_M / TAP_S, shown in ps and as the slave-minus-master offset | 05h, 06h |
| X4 | **Capture:** choose trigger and pre-trigger, arm, wait for `done` (progress bar, Cancel), dump 8192 words (about 0.36 s at 921600 Bd). The raw file uses the `rx_decode.py` format (`# key=value` header, one hex word per line). | 02h–04h, 0Bh–0Dh, 12h, `D` |
| X5 | **Decoder** (port of `../../Receiver/host/rx_decode.py`): clock and data recovery on the interleaved samples, NRZI, SYNC, unstuffing, HS EOP, PID, CRC5 / CRC16, t_on / t_off of the squelch. The result is a packet table. Extension: FS mode (12 Mb/s, about 160 samples per bit, FS EOP = SE0 SE0 J); the 8.5 µs buffer holds about 100 FS bits, enough for short FS packets. LS (1.5 Mb/s) does not fit and is checked through the line state only. | — |
| X6 | **Waveform viewer:** tracks for RX_OUT (master, slave, interleaved), SQUELCH_A and DISC_A, plus the decoded bits / bytes / packets. Zoom, pan, two cursors with Δt, error markers. Opens saved captures offline. | — |
| X7 | Compare against the expected packet: TX Test_Packet, a user-buffer shadow or a file; the result is a bit error map. | — |
| X8 | Counters SQ_CNT / DC_CNT with rates and reset-free differencing (16-bit wrap) | 0Eh–11h |
| X9 | **Squelch sweep** [A]: step V_SQ, count SQUELCH_A falls per step, plot count against code, find the trip code and store the scale factor in the calibration DB | 07h, 08h, 0Eh |
| X10 | **Disconnect sweep** [A]: the same with V_DISC / DC_CNT | 09h, 0Ah, 10h |
| X12 | **Digital eye / jitter histogram** without a scope: the RX_OUT edge positions in the capture (0.52 ns sample grid) against the recovered bit clock, as a histogram and a 2-UI eye of the comparator output. It shows timing margin and duty-cycle distortion at the receiver output, but not the analog amplitude. | — |
| X11 | Procedure **RX bring-up** (rx_board.md §10, steps 2–8): rails [M]; ID / lock / DAC defaults [A]; squelch and disconnect calibration [A+M]; capture + decode [A]; tap adjustment [A]; RX_EN off check [A] | |

### 3.5 PLL block

| # | Function | Registers |
|---|---|---|
| P1 | Control: PLL_EN, OPEN_LOOP, REFSRC (with the external frequency entered for SMA), LED, LOL_CLR | 01h |
| P2 | Divider setup: REFSEL + REAL26 (table view of R / N / CPI / PFD / N_eff), MUXSEL, expert R / N / CPI with PROG and the computed ICP and f_vco | 02h–09h |
| P3 | Open-loop VTUNE DAC (mV) | 0Ah, 0Bh |
| P4 | Live view: lock / lol / refsel_err / MUXOUT / alive; VTUNE (V); f_bit from FCNT (MHz and ppm against 480 MHz); T_LOCK / T_DLD; PHASE + valid; PH_ERR; FB_DIV. Strip chart of f_bit and VTUNE over time. | 0Ch–18h |
| P5 | **VCO tuning curve** [A]: open-loop sweep of the DAC, f(VTUNE) plot, 480 MHz crossing, Kvco; pass window 480 MHz at 2.6–3.5 V and Kvco ≈ 20 MHz/V; C_P hint when the curve is out of range (pll_board.md §10.3) | |
| P6 | **Lock-time statistics** [A]: n PLL_EN cycles with an adjustable off time; histogram, min / mean / max of T_LOCK and T_DLD, lock rate; limit 50–100 µs | 01h, 12h–15h |
| P7 | **Reference cases** [A]: 24 MHz, 19.2 MHz (FCNT 51200), 26 MHz (no lock and refsel_err expected), 26 MHz REAL26 (lock), each with the expected FCNT | |
| P8 | **Restart phase statistics** [A]: n restarts, PHASE histogram, PH_ERR = 0 check | 16h, 17h |
| P9 | Frequency stability [A]: long FCNT log, mean, standard deviation, drift in ppm/min | |
| P10 | Procedure **PLL bring-up** (pll_board.md §10): rails [M]; P5–P8 [A]; J7 counter [M]; phase noise / spurs at J6 / J7 [M] | |

### 3.6 CDR block

| # | Function | Registers |
|---|---|---|
| D1 | Control: CDR_EN, FF_SET, data source (SMA / FPGA pattern / RX loop), coarse source (open / external = PLL on board / DAC B), VCO_OFF, CLR | 01h |
| D2 | Pattern generator: idle / HS packets / PRBS7 / clock; TXLEN; TXGAP shown in ns | 02h–04h |
| D3 | Tuning: DAC A (V_A) and DAC B (coarse) in mV; IDELAY tap in ps | 05h–09h |
| D4 | Live view: status bits; f(CLK_RX) in MHz and ppm (gate 17.5 ms); CDR_CH_OUT in V; counters TXPKT / RXPKT / RXOK / LOSTS (mean) / LOSTMAX / LOSTMIN / PBITS / PERR; the BER computed with the 95 % upper limit when there are no errors | 0Ah–25h |
| D5 | **Frequency calibration** [A]: secant search on V_A to 480 MHz ± tolerance with a free-running VCO; the result goes to the calibration DB | |
| D6 | **Tuning curves** [A]: coarse and V_A sweeps, f and CDR_CH_OUT plots, slope, 480 MHz point; pass window coarse 2.4–3.7 V | |
| D7 | **Packet lock test** [A]: TXLEN / TXGAP, duration, detuning list (for example V_A ± 0.5 %); TXPKT / RXPKT / RXOK, SYNC bits lost (limit ≤ 8) | |
| D8 | **BER test** [A]: PRBS7 or clock pattern, duration or target BER; live counter; result with confidence bound (PRBS7 counts 3 per error) | |
| D9 | **Bathtub / eye scan** [A]: BER for each IDELAY tap 0–31, bathtub plot in ps, choose the eye centre automatically and write it back | 05h |
| D10 | External data mode [M]: SMA source with a set rate offset / jitter (entered by hand), lock / BER / CDR_CH_OUT logged per setting; jitter-tolerance table | |
| D11 | Procedure **CDR bring-up** (cdr_board.md §10): D5–D9 with limits, plus the manual scope / spectrum steps | |

### 3.7 Cross-block tests on the all-in-one board

These tests change the block once or several times, through C4 or automatically with FW-1. Settings stay in a block while it is deselected: for example, TX keeps transmitting with repeat while the switches select RX.

| # | Function |
|---|---|
| X-1 | **TX → line → RX loopback:** TX HS Test_Packet (or a user / PRBS packet) with repeat and HS_TERM_EN; RX capture on the squelch trigger; decode and compare (X7); t_on / t_off; tap optimisation (TAP_S sweep with an error count per tap). Repeated for each TX_AMP. |
| X-2 | **Squelch / disconnect calibration matrix:** TX_AMP × V_SQ (and the termination on / off for V_DISC, about 800 mV without far-end termination) → trip map; the scale factor goes to the calibration DB. Each TX_AMP step needs a block change, so this test is practical only with FW-1 or a lot of switching; without FW-1 the steps are coarse. |
| X-3 | **TX → RX → CDR (D2):** CDR data source = RX loop; TX HS packets; CDR RXPKT and SYNC bits lost on the real line. RXOK is not used, because the CDR's checker expects its own payload. |
| X-4 | **PLL → CDR coarse:** PLL locked at 480 MHz, CDR coarse source = external; D5 calibration; frequency tracking while the PLL reference changes. |
| X-5 | **Full board bring-up wizard:** power → bitstream → TX → RX → PLL → CDR → X-1…X-4. It can resume after a stop and produces one report per board. |

### 3.8 Procedures, limits, results

| # | Function |
|---|---|
| Q1 | Procedure runner: steps with the instruction text (localized), a picture or diagram, automatic actions, manual entry fields with units, limits, pass / fail / skip, notes. Pause, resume and repeat a step. |
| Q2 | Limits file (`limits/*.yaml`): each limit with its source (USB 2.0 section or board-doc section); it can be edited without rebuilding. |
| Q3 | Results: JSON per run (machine-readable: settings, raw data, verdicts); CSV for every sweep, in the column format of the Python host scripts; **HTML report** with SVG plots (prints to PDF). |
| Q4 | Calibration database per board serial (JSON): V_SQ / V_DISC scale, CDR V_A at 480 MHz (+ temperature), IDELAY centre taps, TX VCRS trim, PLL curve centre. Applied to the conversions (X2) and to the default settings. |
| Q5 | Plots: zoom, cursors, overlay of earlier runs or another board, export to PNG / SVG / CSV |

### 3.9 Two-board tests over the USB-C cable

Board A transmits and board B receives; every test also runs in the other direction (B → A), so both boards' TX and RX are characterised. The TX interlock (section 1.3) is always active. The usual switch positions are given in brackets.

| # | Function |
|---|---|
| Y1 | **HS A → B, RX capture** (A: TX, B: RX): A sends Test_Packet / user / PRBS7 packets with repeat; both HS terminations on; B captures on the squelch trigger, decodes and compares (X5, X7); t_on / t_off; B's TAP_S sweep. Result next to the same test on board B's own loop (X-1), so the effect of the cable and of the second board's load shows directly. |
| Y2 | **HS A → B, CDR** (A: TX, B: CDR with data source = RX loop): RXPKT against A's PKT_CNT, SYNC bits lost (mean / max), B's CLK_RX frequency against 480 MHz, run for minutes with A's GAP varied. This is the closest the bench gets to a real HS receiver: separate clocks, real cable. |
| Y3 | **Squelch calibration over the cable:** A steps TX_AMP, B sweeps V_SQ (X9) at each step → trip map at the far end, including cable loss; compared with the near-end map (X-2). |
| Y4 | **Termination matrix:** A's and B's HS_TERM_EN in all four combinations, with A transmitting. B measures squelch and disconnect counts; A's own RX (A: RX, with its TX left running) sees about 800 mV when B's termination is off, so **A's disconnect detector (DISC_A) trips as a host's would on a device unplug**. Result: a table of SQ_CNT / DC_CNT per combination, compared with the expected trips. |
| Y5 | **FS / LS attach and line state:** B as device (DP pull-up on, or 1.5 kΩ D− pull-up on the fixture for LS), A as host (PD_EN0 / PD_EN1 on). A reads the line state through TX STATUS RXDP / RXDM / RXRCV: SE0 with no pull-up, J after attach, back to SE0 after detach. With the DP pull-up switched by the program, this also gives the attach / detach timing as the PC sees it. |
| Y6 | **FS packets A → B:** A sends a user packet at FS; B captures it (trigger: RX_OUT edge) and decodes it in FS mode (X5). B's TX STATUS shows the static line levels. |
| Y7 | **Device chirp:** B (device: pull-up on, termination off) sends chirp K for 1 ms; A captures it (trigger: RX_OUT edge or DISC_A) and measures level and duration as far as the 8.5 µs buffer and the counters allow. The host's K-J chirp sequence back is not a TX pattern today; a pattern extension (FW-8) would allow the full handshake between the two boards. |
| Y8 | **Long-run soak:** Y2 for hours, logging the error and SYNC-lost counts per minute together with both boards' PLL / CDR frequencies, so drift and rare errors can be seen. |
| Y9 | **Two-board report:** one report covering both boards, the cable (type, length, entered by the user) and every Y test in both directions. |

### 3.10 Oscilloscope: eye diagrams and edge measurements

The scope module is vendor-independent: the analysis works on waveform files, and live control is a thin driver layer per scope family.

| # | Function |
|---|---|
| E1 | **Waveform import:** CSV (time, voltage, one or two channels) and the binary formats of the scope finally chosen; differential = CH1 − CH2 when two single-ended channels are used. |
| E2 | **Live acquisition over SCPI:** LAN (raw socket port 5025, or VXI-11 / HiSLIP) or USB-TMC through VISA. Functions: identify (`*IDN?`), set up channels / timebase / trigger for a USB measurement, single acquisition, waveform download, screenshot. One driver class per scope family; a "generic SCPI" driver with editable command strings covers others. |
| E3 | **Eye construction:** software clock recovery on the waveform (per packet: an edge-based fit of the 480 Mb/s bit clock), then 2-UI overlays of many bits from many acquisitions, drawn as a density map. |
| E4 | **Mask test:** the USB 2.0 HS eye templates (spec §7.1.2.2, templates 1–4; the template is chosen by the measuring point: near end or after the cable) with mask hits and mask margin (the largest scale of the mask with no hits). |
| E5 | **HS measurements:** differential amplitude (J / K level), 10–90 % rise and fall times, eye height / width, TIE jitter histogram and peak-to-peak jitter, crossing level, EOP width. |
| E6 | **FS / LS measurements** (automating the [M] steps of T9): rise / fall times, t_r / t_f matching, crossover voltage VCRS on every transition, SE0 / EOP widths, with the limits of USB 2.0 §7.1 and the D10 trim record. |
| E7 | **Automated runs:** the program sets the TX (preset T7, for example HS Test_Packet with repeat), arms the scope, acquires N records and builds the eye. Sweeps: eye per TX_AMP, per TX_LEAD / TX_LAG, per termination combination (Y4), near end vs. far end. |
| E8 | **Comparison:** overlay of the measured eye with the digital eye of X12 and with simulation results (`../../Transmitter/sim/results/`), and of board A against board B. |
| E9 | Results: eye images (PNG / SVG), numbers and mask margin in the report; raw waveforms optionally archived. |

**What the scope should be able to do** (for the choice of the instrument):

| Measurement | Bandwidth | Sample rate | Probing |
|---|---|---|---|
| HS eye, edges, jitter (USB 2.0 HS edges ≥ 500 ps, 10–90 %) | **≥ 2.5 GHz** recommended. With 1–2 GHz the eye is usable for comparison, but rise time and mask margin come out pessimistic (a 1 GHz scope's own rise time is about 350 ps). | ≥ 10 GS/s (5 GS/s is the minimum) | differential probe ≥ 2.5 GHz at the connector, or a USB-C → SMA test fixture into two 50 Ω channels. With the 50 Ω inputs as the far-end load, the receiving board's HS_TERM_EN must be off. |
| FS / LS edges and VCRS | ≥ 200 MHz | ≥ 1 GS/s | two passive probes (10×), 50 pF load per wire on the fixture (600 pF extra for LS) |
| Record length, interface | — | ≥ 1 Mpts per channel; segmented memory helps for packet bursts | SCPI over LAN or USB-TMC, waveform export in binary or CSV |

The analysis (E3–E6) is written and tested against synthetic waveforms and the SPICE results before the scope arrives. Only E2 depends on the scope model.

**Chosen (2026-12-03): Tektronix TDS7404**, connected over LAN (VXI-11): 4 GHz, 10 GS/s on two channels, 100 ps rise time (user manual). All inputs are 50 Ω (TekConnect):

Probe set (decided 2026-12-04): **2 × P7350, 2 × P6243, 2 × TCA-BNC**. Probe figures from memory, to be checked against the datasheets when they arrive:

| Probe / adapter | Use |
|---|---|
| P7350 (differential, 5 GHz, TekConnect) | HS on the live link (termination sweep): D+ − D− on one channel, `--tek-diff CH`. Full bandwidth, no common mode. The second one: the other board's connector, or a spare. Not for FS / LS (no VCRS) |
| 2 × P6243 (single-ended active, 1 MΩ, 1 GHz) on TCA-BNC, one per wire | FS / LS (edges, VCRS, single-ended levels), HS common mode. HS eye through it is indicative only (SR15: bandwidth under 2.5 GHz) |
| TCA-BNC alone (50 Ω BNC input) | HS eye through the USB-C → SMA fixture with SMA–BNC cables: `--load 50`, the receiving board's HS_TERM_EN off. Never for FS / LS |

The live driver takes D+ / D− on two channels (FS / LS) and, with `diff=`, HS from the differential channel alone (E2; tested against the simulated instrument only).

---

## 4 Software architecture

```
┌─────────────────────────────── UI (skin: Win 3.11 | modern) ───────────────────────────────┐
│ main window (Program Manager style)  block windows  console  capture viewer  plots  wizard  │
└───────────────▲─────────────────────────────▲──────────────────────────────▲───────────────┘
                │ view models (no I/O)          │ procedure events             │ tr("key")
┌───────────────┴──────────────┐  ┌────────────┴─────────────┐  ┌─────────────┴────────────┐
│ block drivers                │  │ procedures / sweeps       │  │ localization             │
│ TxBlock RxBlock PllBlock     │  │ runner, limits, results,  │  │ lang/*.json, fonts       │
│ CdrBlock + shadow state      │  │ calibration DB, reports   │  └──────────────────────────┘
└───────────────▲──────────────┘  └────────────▲─────────────┘
                └──────────────┬───────────────┘
┌──────────────────────────────┴───────────────────────────────┐
│ protocol: frames, batching, latched multi-byte, dump,        │  regmap (generated from
│ block-ID guard, read-back verify, action-bit masking         │  regmap/aio_regmap.yaml)
└──────────────────────────────▲───────────────────────────────┘
┌──────────────────────────────┴───────────────────────────────┐
│ transport: Win32 COM (overlapped I/O, worker thread) |       │
│ emulator (in-process) | TCP (to the Python emulator) | replay│
└──────────────────────────────────────────────────────────────┘
```

- **Layer rule:** everything below the UI is a separate static library (`afecore`) with no UI dependency. It is tested on its own and could later be used from a CLI or Python binding.
- **Threading:** one I/O worker thread per port, with a command queue in two priorities (user actions before polling). Procedures run on their own thread and talk to the workers through futures. The UI never blocks.
- **Session with several boards:** a `Session` holds one `Board` per connection (role A / B, serial number, calibration, the shadow state of its four blocks). Procedures address boards by role (`A.tx`, `B.cdr`). Two-board steps run on both workers in parallel; a common time base (QueryPerformanceCounter) stamps every transaction, so the logs of both boards can be merged. The TX interlock (section 1.3) is a session rule that every TX start goes through.
- **Scope driver:** `IScope` (identify, configure, arm, acquire, download) with drivers per family and an offline driver for files. The analysis (eye, mask, edge measurements) is a separate library with no I/O, so it can be tested on synthetic waveforms.

### 4.1 Transport

- Win32 `CreateFileW(L"\\\\.\\COMn")`, DCB 921600 8N1, no handshake, `PurgeComm` on open, overlapped `ReadFile` / `WriteFile` with timeouts.
- **One frame (or batch) = one `WriteFile`,** so a frame is never cut in the middle. That keeps the FPGA command state machine from getting out of step.
- Alternative transports behind the same interface:
  - `EmulatorTransport` (in-process board model);
  - `TcpTransport` (Python emulator, or a remote bench PC);
  - `ReplayTransport` (plays back a recorded transcript in tests).

### 4.2 Protocol rules (from section 1.1)

1. **Batching:** a list of reads is sent as one write of 2·n bytes; the reply is n bytes. Expected cost: the line time (≈ 33 µs per read) plus one USB latency per batch (1 ms with the latency timer at 1 ms, 16 ms by default). A full CDR status (38 registers) then takes about 2.3 ms or 17 ms.
2. **Block-ID guard:** every poll batch starts and ends with `R 00`. If the letters differ from the expected block (a switch flipped during the batch), the batch is discarded and C3 reports the change.
3. **Multi-byte reads:** low byte first, consecutively, never interleaved with another latched value.
4. **Writes:** writable registers can be verified by reading them back (on by default for procedures and profiles). Pulse bits (PLL CTRL[5], CDR CTRL[7], RX TRIG[7]) are cleared in every read-modify-write (`pulse_mask()` of the generated register map) and issued as separate writes.
5. **Dump:** exclusive. The queue is locked until 4·n bytes have arrived or the timeout (n·43 µs + 0.5 s) expires. After a timeout: purge, wait 2 ms, then read ID to resynchronize. The CH340 has no flow control. The buffer does not change until the next arm, so the dump is read in chunks (`D` with offset; 1024 words by default). A chunk that is short or times out is read again. Optionally the dump is verified: with FW-7 each chunk is read once and checked against `DUMP_CRC` (arguments and data); with an older bitstream every chunk is read twice and compared (twice the time: about 0.7 s for the full buffer). S3 decides whether the verified dump stays on by default.
6. **Resynchronization after an error** (timeout or a wrong ID): purge the port, wait 19 ms (longer than the 17.5 ms command timeout of FW-3 and the select settle time), then read ID up to 3 times.
7. **Timing assumptions are constants in the register-map file** (FCNT gate times, ADC update rates, snapshot period). Sweeps wait at least two gate times after a write.

### 4.3 Block drivers

- Typed accessors (`tx.setSpeed(Speed::HS)`, `cdr.readCounters()`) built on generated register / field descriptors.
- Unit conversions in one place, for example:
  - TX: code = 1200 + 30·(TX_AMP − 8);
  - PLL: f_bit = 8·FCNT·f_ref / 2^14;
  - CDR: f = 8·FCNT·60 MHz / 2^20;
  - ADC: V = code·5.02 / 4096.
- Shadow state per block (C5): what was last read or written, with a time stamp.

### 4.4 Procedures and sweeps

- Procedure logic is code: Python first, then C++.
- Texts, limits and default parameters are data (`lang/`, `limits/`, `procedures/*.yaml` for the step lists). The same data files are used by the Python prototype and the C++ application.
- Each sweep / statistic produces a `Result` object (settings, raw table, derived values, verdicts), which feeds the plots, CSV, JSON and the report.

### 4.5 Board emulator

- A model of the four register maps with plausible behaviour:
  - VCO curves with Kvco and noise;
  - PLL lock after a delay;
  - squelch counts as a function of V_SQ and TX_AMP;
  - CDR BER as a bathtub over the IDELAY taps;
  - capture buffer filled from a recorded or simulated packet.
- It follows the protocol details of section 1.1: no write reply, latch on the low byte, bytes dropped during a dump, and the SW1:SW0 select with the 1.1 ms settle.
- **Two board instances and a cable model:** the line state of the two emulated boards is shared, so A's TX reaches B's RX / CDR with a set loss, delay and frequency offset; both terminations, the pull-ups and the TX interlock act on it. Two TX blocks driving at once is reported as an error.
- Faults can be injected: timeout, garbage byte, switch flipped mid-batch, unplug, a lost byte in a dump (CH340 overrun), random writes from a floating `uart_rxd`.
- A synthetic waveform generator (HS / FS / LS packets with set edges, jitter, noise and amplitude) feeds the scope analysis tests.
- The Python version is the reference. The C++ version is a port, used for the "Demo mode" of the application and for unit tests.

---

## 5 Repository layout (this directory)

```
Software/
  SOFTWARE_PLAN.md            this plan
  README.md                   layout, commands, status
  run_checks.sh               every check that runs on Linux (S0: CHECKS PASSED)
  regmap/                     [S0, done]
    aio_regmap.yaml           single source of the four register maps (5.1)
    regmap_lib.py             loader + schema validation
    check_regmap.py           drives the real *_ctrl.v in Icarus and compares with the YAML
    gen_regmap.py             -> proto/afebench/regmap_gen.py, win/afecore/include/afe/regmap_gen.hpp
    test_regmap.py            unittest: schema errors, generator, C++ header, RTL probe + mutations
  proto/                      Python prototype (S1–S3)
    afebench/                 regmap.py limits.py [S0]; transport.py protocol.py blocks.py emulator/ [S1, done];
                              usb.py rxdecode.py session.py results.py sweeps.py cross.py general.py
                              procedure.py emulator/capture.py emulator/truth.py [S2, done];
                              bench.py cable.py [S2b, done]; scope/ eye/ report/ [S3, S6, S8]
    afebench_cli.py           command-line front end (covers rx/pll/cdr_host.py + TX) [S1, S2]
    tests/                    unittest (stdlib; pytest also runs them): protocol, emulator, functions, procedures, decoder parity
  shared/
    lang/en.json ru.json …    UI and procedure texts
    limits/aio_limits.yaml    test limits with sources [S0, done]
    procedures/*.yaml         step lists of the guided procedures (T9, X11, P10, D11, X-5) [S2, done]
    json/                     JSON copies of limits/ and procedures/ for the C++ core (gen_json.py) [S4, done]
    golden/                   golden scenarios: ops, transcripts, results for the C++ parity tests [S4, done]
  shared/fonts/               Noto Sans Regular / Bold, Noto Sans Mono + OFL.txt [S5, done]
  win/                        C++ (S4–S7); CMake (VS 2022 opens it directly; no .sln)
    CMakeLists.txt
    afecore/                  static library: transport, protocol, session, blocks, procedures, emulator [S4, done]
    afescope/                 static library: scope drivers (SCPI over socket / VISA), eye, mask, edge measurements
    afeui/                    application [S5, done]: src/app (App, BoardWorker), src/ui (windows), src/skin
                              (both skins: theme, widgets, MDI chrome, icons), src/platform (afebench.exe Win32 +
                              D3D11, afeui_shots headless + software rasterizer); shots/ (reference screenshots);
                              tests/ (threaded worker)
    third_party/              CMake FetchContent of Dear ImGui, ImPlot, FreeType, stb (SHA256-pinned); LICENSES.md [S5]
    tests/                    GoogleTest: unit, golden replay + C++ emulator parity [S4, done]
    installer/                Inno Setup script [S7]
```

The existing scripts `../../{Receiver,PLL,CDR}/host/*.py` stay unchanged, because the board docs refer to them. The prototype imports `rx_decode.py` from its location instead of keeping a second copy.

### 5.1 Register-map file

`regmap/aio_regmap.yaml` (the schema is in its header). An excerpt:

```yaml
      - name: DACA
        addr: 0x06
        width: 16
        access: rw
        reset: 2600
        commit: high              # the DAC is written when the high byte arrives
        triggers: [dac_cs_n]      # every high-byte write starts an SPI frame
        fields:
          - {name: V_A, bits: "11:0", access: rw, unit: mV, doc: "fine bias / frequency trim"}
      - name: FCNT
        addr: 0x0D
        width: 24
        access: ro
        latched: true             # read low byte first: it latches the higher bytes
        rtl: ["fcnt"]             # read value = this controller input
```

- **`check_regmap.py` checks the YAML against the RTL's behaviour, not its comments.** For each block it generates an Icarus testbench around the controller, drives fixed signature values on every input, and talks to it over its UART. It then checks:
  - every address after reset (rw → reset value; ro → const or the `rtl` source; wo and unmapped → 00h; the TX aliases);
  - FFh / 00h / reset written to every byte of every rw register and read back;
  - activity on the watched outputs per write (DAC / ADF4002 frames, pulse toggles);
  - the RX dump against a model of the capture buffer, including the address wrap;
  - all registers after restoring them.
  About 1000 transactions, 4 s. The tests also check that wrong YAML (a reset value, a commit rule, a missing trigger, a shifted status source, a port width) makes it fail.
- **`gen_regmap.py`** writes `proto/afebench/regmap_gen.py` (data) and `win/afecore/include/afe/regmap_gen.hpp` (C++20: address and field constants, constexpr tables, `readback()`, `pulse_mask()`), so neither side has a hand-written copy. Both files are committed (the Windows build needs no Python); `--check` fails when they are out of date.
- Known limit of the probe: two 1-bit inputs swapped in an `rtl` list go unnoticed when their signature bits happen to be equal.

---

## 6 User interface: Windows 3.11 style

### 6.1 Technology (decided)

**Dear ImGui + ImPlot** on the Win32 + Direct3D 11 backend, built in Visual Studio 2022. (S5: the four libraries are fetched by CMake FetchContent at SHA256-pinned versions instead of vcpkg, so the same CMake tree builds on Windows and in the Linux checks without a package manager.)

Reasons:
- The look is completely under the program's control. The 3.11 skin is a theme module (colours, metrics, fonts) plus a few custom widgets, not a fight with native controls.
- ImPlot covers every plot needed: tuning curves, histograms, the bathtub, the waveform viewer with about 64 k samples, and strip charts.
- Immediate mode makes switching language or skin at run time trivial.
- MIT licensed and has no runtime dependencies.

Alternatives considered:
- **MFC / Win32 with owner draw:** the most native, but every control (buttons, scroll bars, non-client area) has to be drawn by hand, and a separate plotting library is needed. About 2–3 times the UI effort.
- **Qt:** strong, but a large dependency, LGPL deployment, and its look has to be pushed away from Qt's own style.

Accepted drawback of ImGui: weaker screen-reader and IME support. That is acceptable for a lab tool. A "modern" skin is kept for readability.

### 6.2 What the skin looks like

- **Main window like Program Manager:**
  - a menu bar (File, Options, Window, Help);
  - "group" windows with icons for the blocks and procedures, like program groups;
  - each block, console, capture or plot opens as a child window inside the main window (MDI style), with tiling and cascading in the Window menu.
- **Window chrome:**
  - title bar navy (000080h) when active, white when inactive;
  - the title text centred;
  - a system-menu box on the left and minimise ▼ / maximise ▲ boxes on the right;
  - a black 1-pixel frame with a thick grey border for resizing.
- **Controls:**
  - grey (C0C0C0h) push buttons with a 2-pixel bevel; the default button has a heavy black border;
  - white edit fields and list boxes with a black frame;
  - checkboxes drawn with a cross;
  - round radio buttons;
  - scroll bars with arrow boxes and a square thumb;
  - group boxes with a grey frame.
- **Fonts:** a bitmap-style sans font in bold for titles and menus, as 3.11's "System" font was.
- **Dialogs:** small and modal, with an icon (i / ! / ?) and OK / Cancel; About box; "Help" opens a built-in help viewer laid out like WinHelp, with the text taken from localized Markdown.
- **Pixel art:** the skin works at integer scales (100 %, 200 %, 300 %), with per-monitor DPI awareness v2. At other DPI settings it uses the nearest integer scale, so pixel art stays crisp.
- **Skin choice:** the skin is chosen under Options → Skin (Windows 3.11 / modern), stored in the user settings, and can be changed while the program runs.

**Assets and licensing:** no Microsoft fonts, icons or bitmaps are copied. The program uses its own icons in the 16-colour style. For the font, it uses a freely licensed bitmap font with Latin and Cyrillic, or one drawn for the project, checked for licence before S5. Noto Sans (OFL) is the fallback for scripts the bitmap font lacks.

S5 decision: no bitmap font was needed. The 3.11 skin renders **Noto Sans Bold** (SIL OFL 1.1, Latin + Cyrillic) through FreeType with monochrome, hinted rasterization at 13 px × scale plus 1 px extra advance, which gives the crisp one-bit look of the System font; the modern skin uses Noto Sans Regular, and both use Noto Sans Mono for tables and the terminal. The fonts ship in `shared/fonts` with `OFL.txt`; the library licences are in `win/third_party/LICENSES.md` and the About box (FreeType credit line as the FTL requires). The WinHelp-style help viewer belongs to S6 (help pages).

### 6.3 Main screen (sketch)

```
┌──────────────────────────── AFE Test Bench ── 2 boards ─────────────────────────────┐
│ File  Options  Window  Procedures  Help                                              │
├──────────────────────────────────────────────────────────────────────────────────────┤
│ ┌─[-]──────── B: CDR Block ────────[▼][▲]┐  ┌─[-]──────── Main ──────────[▼][▲]┐   │
│ │ [x] CDR_EN   [ ] FF_SET   [ ] VCO_OFF   │  │  [TX]   [RX]   [PLL]   [CDR]       │   │
│ │ Data:  ( ) SMA  ( ) FPGA  (•) RX loop   │  │  [Console] [Capture] [Log]          │   │
│ │ Coarse:( ) open (•) PLL   ( ) DAC B     │  └────────────────────────────────────┘   │
│ │ V_A  [ 2600 ] mV   Coarse [ 3120 ] mV   │  ┌─[-]────── Procedures ──────[▼][▲]┐   │
│ │ IDLY [ 19 ] = 1484 ps                    │  │ [TX bring-up] [RX bring-up]        │   │
│ │ CLK_RX 480.0213 MHz  (+44 ppm)          │  │ [PLL bring-up] [CDR bring-up]      │   │
│ │ RXPKT 12034  RXOK 12034  lost 5.2/7/4   │  │ [Loopback] [Board wizard]          │   │
│ │ BER < 2.1e-11 (95 %)                    │  └────────────────────────────────────┘   │
│ │ [ Calibrate ] [ BER ] [ Eye scan ]      │                                           │
│ └─────────────────────────────────────────┘                                           │
├──────────────────────────────────────────────────────────────────────────────────────┤
│ A: TX  COM7 ● AIO-0001 │ B: CDR (11) COM9 ● AIO-0002 │ 2×310 req/s │ scope ● │ EN  │
└──────────────────────────────────────────────────────────────────────────────────────┘
```

---

## 7 Localization

- **All visible text goes through `tr("key")`.** That covers menus, dialogs, status texts, procedure steps, limit descriptions, report text and help pages. Register and field names (`CDR_EN`, `FCNT`) and units are not translated.
- **Files:** `shared/lang/<code>.json`, UTF-8, one flat key → text table plus the language's plural rule and number format. Placeholders are `{0}`, `{1:.3f}`, so a translation can reorder them. Help pages are `shared/lang/<code>/help/*.md`.
- **First languages:** English (reference, always complete) and Russian. A new language means adding a file; no rebuild is needed. Missing keys fall back to English and are listed in the log.
- **Run-time switch:** Options → Language; no restart.
- **Fonts:** the font atlas is rebuilt with the glyph ranges of the language. CJK needs a large atlas; if it is needed, glyphs are loaded on demand.
- **Numbers:** the UI uses the language's decimal separator. CSV, JSON and report data always use the invariant format (`.`, ISO 8601 dates), so results compare across languages.
- **Checks (CI):**
  - `check_lang.py` fails on missing or unused keys, placeholder mismatches and non-UTF-8 files;
  - a "pseudo-language" (text ~30 % longer, with accents) catches clipped layouts.
- **Layout:** left-to-right scripts only in v1; Arabic and Hebrew are out of scope.

---

## 8 Quality and testing

| Level | What | Where |
|---|---|---|
| Unit | Protocol framing, batching, latch order, action-bit masking, conversions, CRC5 / CRC16, decoder, BER statistics | unittest / GoogleTest |
| Emulator integration | Every function of section 3 against the emulator, including the injected faults (4.5) | unittest / GoogleTest |
| **Parity Python ↔ C++** | The prototype records transcripts (byte streams + results) against the emulator in `shared/golden/`. The C++ tests replay them and must send the same bytes and compute the same results (tolerances for floats). The decoder gets the same check on saved captures. | GoogleTest |
| Register map | `check_regmap.py` against the RTL behaviour (Icarus), `gen_regmap.py --check`, `regmap_static_test.cpp` | `run_checks.sh`, Linux CI |
| Localization | `check_lang.py`, pseudo-language screenshot run | CI |
| Static analysis | MSVC `/W4 /WX /analyze`, clang-tidy, AddressSanitizer build | VS / CI |
| Hardware | Each procedure on both real boards, and the Y tests in both directions; the measured values are compared with the board docs' expectations | bench, phases S3 and S7 |

CI: GitHub Actions `windows-latest` for the C++ build and tests (vcpkg cache); `ubuntu-latest` for the Python prototype and the checks.

---

## 9 Prototype → port strategy

1. **The Python prototype comes first and is headless:** library + CLI (`afebench_cli.py`), plots with matplotlib. It must be usable for the **first bring-up when the PCBs arrive**, without a GUI. It replaces the switch-and-script workflow with one tool that knows all four blocks, including TX, which has no host script today.
2. **The UI is not prototyped in Python.** The look is iterated directly in C++/ImGui, which is fast, so no second UI has to be thrown away.
3. **Port order:** regmap generator → transport / protocol → block drivers → emulator → sweeps / procedures → decoder → reports. Each step is done only when its parity tests pass.
4. **After the port, Python stays** as the scripting / automation tool. It is not developed further except for parity fixes; new features go to C++ first.

---

## 10 Proposed FPGA extensions (outside this directory, optional)

The software works without them, but each one removes a limitation. Each would be a change to `../fpga/rtl/` with a test in `../fpga/sim/tb_aio_fpga_top.v`.

| ID | Change | Benefit |
|---|---|---|
| **FW-1** | **Block select over the UART. Done** (2026-12-02), active from the next bitstream build: `53h A5h 30h+k` selects block k, `53h A5h 2Dh` returns to the switches (`aio_uart_sel`). Accepted only at a frame boundary and not during a dump; lasts until the switches move. | Cross-block tests (X-1…X-5) run without anyone at the switches. The software falls back to guided switching on an older bitstream. |
| FW-2 | Version / build register in each block (version, date). TX decodes only addr[3:0] and uses all 16 addresses, so TX needs a wider decoder first. | The software can check compatibility and show the version in reports. |
| **FW-3** | **Command timeout. Done** (2026-12-02), next bitstream: 17.5 ms (2^20 clk60 cycles) of idle line return all command state machines to 0. A resync byte such as `FFh`, as first proposed, cannot work: it is legal register data, so a cut `W addr` would write it. | Clean recovery after a cut frame; `resync` waits 19 ms. A host must not pause longer than 17.5 ms inside a frame. |
| FW-4 | Read the FRU EEPROM serial number over the UART | Automatic board identity (C10). |
| FW-5 | Optional: SW1:SW0 and the selection readable in a register | The UI can show the switch position even when FW-1 has overridden it. |
| **FW-6** | **`PULLUP true` on `uart_rxd` (JA3) in `gen_xdc.py` / the XDC** (one line). **Done** (2026-11-30); active from the next bitstream build. | A missing or unpowered CH340 no longer leaves the FPGA input floating, so noise cannot write registers or block the select (section 1.3). |
| **FW-7** | **Dump CRC. Done** (2026-12-02), next bitstream: RX 13h / 14h `DUMP_CRC` (CRC-16, 1021h, init FFFFh, over the 4 argument bytes and the data), 15h `FEAT`[0] = 1. The dump format is unchanged. | The verified dump reads each chunk once instead of twice (twice with an older bitstream). |
| FW-8 | Optional: TX pattern "host chirp" (K-J pairs of 40–60 µs, as a host sends after a device chirp) | The full HS detection handshake between board A (host) and board B (device), Y7. |

---

## 11 Phases, deliverables, status

Effort is in person-weeks (pw) for one developer, as a rough estimate.

| Phase | Content | Deliverable / acceptance | Effort | Status |
|---|---|---|---|---|
| S0 | Register-map YAML of all four blocks + `check_regmap.py` + code generator; limits from the board docs (§10) and the USB3320 datasheet tables. The procedure step lists moved to S2, where they are written together with the procedure code. | `run_checks.sh`: REGMAP CHECK PASSED on all four controllers, generated files current, C++ header compiles (g++ `-Wall -Wextra -Werror -pedantic`), 24 unit tests | 1 pw | **done** (2026-11-30) |
| S1 | Python: transport, protocol (4.2), block drivers, emulator, unit tests | All protocol rules tested with fault injection; CLI `status / set / raw` for every block | 2 pw | **done** (2026-11-30): 56 prototype tests; the emulator passes the RTL-checked `check_regmap` operation list of all four blocks; `run_checks.sh` CHECKS PASSED |
| S2 | Python: sweeps and statistics (T8, X4–X10, P5–P9, D5–D9), guided-switch cross-block tests (X-1…X-4), CSV / JSON results | Every function of section 3 can be run from the CLI against the emulator; **ready for the PCB arrival** | 2 pw | **done** (2026-11-30): see 11.1; 110 prototype tests; the full board procedure (X-5, 40 steps) passes on the emulator and fails the right steps on emulated bad boards |
| S2b | Python: two-board session (roles, identify, location paths, TX interlock), cable model in the emulator, Y1–Y9 | Y1–Y9 run against two emulated boards; interlock prevents two talkers | 1.5 pw | **done** (2026-11-30): see 11.2; 127 prototype tests; Y1–Y8 pass in both directions on two emulated boards, the emulator records no second talker, and the same starts without the interlock are flagged |
| S3 | **Bring-up on the real boards** with the Python tool: CH340 link check (C7, verified dump), board A and B each through the board docs §10, then the Y tests over the cable; record golden transcripts and captures; correct the emulator with measured behaviour | Board docs §10 executed on both boards; dump error rate known; feedback on hardware issues; golden data committed | 2–3 pw (depends on the boards) | open |
| S4 | C++ core (`afecore`): port, GoogleTest, parity with the golden data | Parity tests green; emulator in C++ | 3 pw | **done** (2026-12-01): see 11.3; 41 GoogleTest tests (12 golden files: replay + C++ emulator, byte-exact); also clean under ASan / UBSan. The golden data come from the emulator until S3 records real boards |
| S5 | C++ UI: main window, block windows, console, plots, capture viewer, Win 3.11 skin + modern skin, font licensing | All of section 3.1–3.7 usable in the GUI; skin review against a reference screenshot set | 4 pw | **done on Linux** (2026-12-01): see 11.4; every 3.1–3.7 function reachable in the GUI (D10 added to the core); 10 reference shots compared pixel-exact in `run_checks.sh`; threaded worker tests clean under ASan / UBSan / TSan. **Open:** the Win32 / D3D11 program and the MSVC build were not compiled here (no Windows toolchain) |
| S6 | Localization (EN, RU), procedure runner GUI, reports (HTML), calibration DB, help pages | `check_lang.py` clean; complete report of one board in both languages | 2 pw | **done on Linux** (2026-12-01): see 11.5; LANG CHECK PASSED (EN / RU, 8 help pages, in `run_checks.sh`); the board bring-up run (X-5) and the Y9 two-board report render completely in EN, RU and the pseudo-language (GoogleTest: no missing text, no English fallback); 14 reference shots incl. RU, pseudo-language, runner, calibration and help. **Open:** opening reports in the browser (`ShellExecuteW`) is in the uncompiled Win32 program |
| S7 | Hardware validation of the GUI, installer (per-user, no admin rights; optionally signed), user guide | Release 1.0 tag; every procedure run on one real board | 1–2 pw | open |
| S8 | Oscilloscope module: E1, E3–E9 in Python first (synthetic waveforms, SPICE results), then in C++ (`afescope`); E2 driver for the chosen scope once it is available | Mask test and edge measurements agree with synthetic waveforms of known parameters; one live HS eye of board A and board B in the report | 3 pw (+0.5 pw per scope family) | **in progress** (2026-12-02): Python part done: E1 (CSV), E2 for the TDS7404 (simulated instrument only, not yet run on the scope), E3–E9, see 11.6; open: E2 on the real scope and the C++ `afescope` |
| S9 (later) | Further instruments (DMM, counter, pattern generator) for the remaining [M] steps; scripting console | — | open-ended | idea |
| FW-6 | `PULLUP` on `uart_rxd`, before the first bring-up | XDC regenerated (done); bitstream rebuild in Vivado (open, not available here) | < 0.1 pw | **XDC done**, bitstream open |
| FW-1, 3, 7 | Block select over the UART, command timeout, dump CRC (section 10) | `tb_aio_fpga_top` PASSED with the new checks 8–10, `run_checks.sh`; bitstream build in Vivado open, not tried on hardware | 0.5 pw | **RTL, Python, C++ done** (2026-12-02), bitstream open |
| FW-2, 4, 5, 8 | Further FPGA extensions (section 10) | `tb_aio_fpga_top` PASSED | 1 pw | proposal |

### 11.1 S2 result

- **Functions:** `afebench_cli.py PORT run ID` runs T3, T7, T8, X4 (with X5, X7, X12), X8–X10, X-1…X-4, P5–P9, D5–D9 and R5. `proc` runs T9, X11, P10, D11 and X-5 from `shared/procedures/*.yaml`. The other functions are CLI commands:
  - C1 `ports`, C3/R4 `watch`, C7 `link-check`;
  - C8/C12 `profile`, C9 `--log`, C10 `--serial`;
  - R1 `regs`, R2 `set`/`pulse`, R3 `raw`, R5 `reset-check`;
  - T2 `tx-packet`, offline X5 `decode`.
  Results go to JSON and CSV (in the host scripts' column formats) and the calibration DB per board.
- **Left for later phases:**
  - C2 (auto-reconnect), C6 (LED dashboard; the LED per block is fixed in S3), X6 and Q5 (viewers): GUI, S5;
  - C11 and Y1–Y9: S2b (done, 11.2);
  - HTML report: S6;
  - FS decoding in X5 (the extension): with real FS captures in S3.
- **Decoder:** `rxdecode.py` gives the same packet tables as `Receiver/host/rx_decode.py` on the same captures (parity test).
- **Emulator:** the capture buffer now holds sampled line data (packets with NRZI, stuffing, SYNC / EOP, jitter, rate offset, master/slave interleave with a path skew, SQUELCH_A / DISC_A). Manual readings are answered from a ground-truth table, so procedures run unattended in tests.
- **Findings for S3** (risks SR16, SR17):
  - The squelch trip (100–150 mV) cannot be reached with TX_AMP alone: its codes 960–1410 give 640–940 mV with one termination and 320–470 mV with both. X-2 uses DAC override codes of about 150–225.
  - The TAP_S optimisation has a second criterion besides the decode errors: the fraction of RX_OUT edges between slave and master sample, which measures the path skew directly (ideal 0.5). This needs edges that slide over the 0.52 ns grid.

### 11.2 S2b result

- **Two boards:**
  - `bench.Bench` holds one session per role (A / B); every result carries "serial (role)" and the direction.
  - The **TX interlock** runs inside `TxDriver.start`: before a TX drives the line, the other board's TX is idled (GO = 0, RPT = 0, DRV_DIS = 1), with a guided switch to its TX block when needed. Whether the other TX may be driving comes from its driver shadow; an unknown state counts as driving.
  - `all_idle()` is the abort path of every cable test and of the CLI.
- **C11:**
  - `boards.json` maps each role to the adapter's USB location path. A swapped COM number, a moved adapter or a missing adapter gives a warning (`afebench_cli.py boards`).
  - `identify` lets the TX LED blink with DRV_DIS = 1, so the line stays idle. LD1 is assumed; S3 fixes the LED.
- **Cable model (emulator):**
  - The line shared by the two boards has a cable loss, added jitter, each board's clock offset (`clk_ppm`) and the 1.5 k D− pull-up of the LS fixture.
  - A TX start while the other board drives is recorded in `line.collisions`.
  - The far board's RX, CDR and captures see the far-end level and the rate difference of the two clocks.
- **Y1–Y9:** `cable.py`, CLI `cable Y1..Y8 [--tx A|B]` and `cable all` (Y9: every test in both directions, one JSON report; HTML in S6).
  - Port forms: `PORT --peer PORT`, `map` (the roles of `boards.json`), `emu2` (two emulated boards).
  - Y3 runs X-2 on the receiving board first if it has no squelch calibration; with it, the far-end trip gives the cable loss (1 dB cable: 1.06 dB found).
  - Y4 judges every combination against the trips expected from the nominal level. A combination within ±10 % of a trip is not judged.
  - Y5 polls the host board's line state after the device board's pull-up write; the attach time is PC-side, with the UART included.
  - Y8 reads both boards' PLL only at the start and the end, because each reading needs a guided switch.
- **FS / LS decoding** (X5 extension, needed for Y6): `rxdecode.analyse_fsls` recovers the bits from the run lengths between RX_OUT edges (160 samples per FS bit) and estimates the bit rate. Saved captures record their speed; `decode` picks the decoder from it.
- **Findings for S3** (risks SR18, SR19):
  - The FS decoder assumes RX_OUT reads the EOP's SE0 as K: a differential comparator at 0 V.
  - Y7 sees at most the 68 µs buffer of the 1 ms chirp. Its duration is a lower bound, and the level is a scope reading.

### 11.3 S4 result

- **Build:** CMake (C++20, `-Wall -Wextra -Wpedantic -Wshadow -Wconversion -Werror`; MSVC `/W4 /WX`). VS 2022 opens `win/CMakeLists.txt` directly, so there is no `.sln`. GoogleTest comes from the system or from FetchContent. `run_checks.sh` builds the core and runs the tests (`build/win`). `-DAFE_SANITIZE=ON` builds with ASan / UBSan.
- **`afecore`** ports every prototype layer, in the order of section 9:
  - `json` (ordered, Python-compatible float output);
  - `regmap` (over the generated header);
  - `transport` (serial Win32 / POSIX, TCP, emulator, record / replay with a shared clock);
  - `protocol`;
  - `blocks`;
  - `usb` and `rxdecode` (HS + FS / LS);
  - `emulator` (board, line, cable, capture builder, truth table), with `pyrandom`, a bit-exact CPython `random`;
  - `results` (limits, Result, calibration DB);
  - `session` (console / emulator / script / recording / replay operators);
  - `functions` (sweeps, cross-block tests, profiles, reset / integrity check);
  - `procedure`;
  - `bench` (TX interlock, board map, the Windows port list, cable tests Y1–Y8, the Y9 report).
- **Shared data:** the C++ core reads JSON, not YAML. `shared/gen_json.py` writes `shared/json/` from `limits/` and `procedures/`; `--check` is part of `run_checks.sh`.
- **Parity:** `proto/make_golden.py` records 12 scenarios against the Python emulator into `shared/golden/`:
  - protocol / drivers (5);
  - functions and procedures per block plus the whole board X-5 (5);
  - two boards with Y1–Y8;
  - operator answers, recorded as `o` events.
  
  The C++ tests run each scenario twice:
  - against the recorded transcript: the same bytes, and the same results to 1e-9;
  - against the C++ emulator: the same transcript, byte for byte, including the virtual time stamps and the operator answers.
  
  Mutations of a result or of an operator answer fail the test.
- **Not ported (later phases):** C9 `decode_log`; the CLI (the GUI takes its place in S5); the scope module (S8).
- **Not tested here (no Windows in this environment):** the MSVC build, the Win32 COM port and `list_ports` (SetupAPI). They are checked on the first Windows build.
- **Known differences:**
  - `integrity_check` without a profile reads the shadow registers in name order; Python reads them in first-use order. Only the read order differs.
  - Python's `TypeError` for a wrong keyword argument is `ArgumentError` in C++.

### 11.4 S5 result

- **Program structure** (`win/afeui`, library `afeui_lib` shared by the two programs):
  - `App`: Program Manager-style host window (menu bar, MDI workspace, status bar), window registry with cascade / tile / minimise to icons, dialogs, settings (JSON).
  - `BoardWorker`, one per role A / B: owns transport, `Link` and `Session`; two-priority job queue (user jobs before polling); polls the ID and the selected block every 0.2 s (adjustable); the UI only reads a `BoardSnapshot` copy per frame. It runs threaded in the application and synchronously (virtual clock, one pump per frame) in the screenshot program.
  - `LogTransport` decodes every transaction for the session log (C9) and wraps the clock, so every wait checks Cancel and the emulator's switch requests; `GuiOperator` turns C4 switch requests, [M] readings and confirmations into modal prompts (the emulator can answer them, as in the CLI).
- **Coverage of section 3.1–3.7:**
  - 3.1: connect dialog with port list, adapter type and USB location (C1, C11 board map), baud, board serial (C10), reconnect after link loss (C2), ID polling and block banner (C3), switch prompts (C4), greyed shadow values with their age (C5), dashboard with LD0–LD7, link statistics, link check and poll rate (C6, C7; FTDI latency hint), profiles with diff and verified apply (C8), session log with filters and export (C9), Identify per board (C11), integrity report after reconnect (C12).
  - 3.2: register console R1–R5 (fields with units and converted values, raw edit, pulse buttons, terminal in the board-doc notation, watch list with change marks, reset check).
  - 3.3–3.6: one window per block with every control item; the automatic functions open a parameter form (defaults from the core) and show their result in a result window (verdicts, derived values, table, plot with column choice, save). PLL: the divider table of pll_board.md §4.2 with the active row marked, expert R / N / CPI with f_PFD, N_eff = 2 N, f_vco and ICP. RX: capture viewer (X5 packet table, X6 tracks with packet annotations and two cursors, X7 against Test_Packet / TX user buffer of board A or B / a file of hex packets, X12 eye histogram, interleave skew, HS / FS decoding, saving in the `rx_decode.py` format).
  - **D10** existed in neither the prototype nor the core: S5 adds `fn::cdr_ext_data` directly in C++ (operator sets each offset / jitter point at the SMA generator; f(CLK_RX), CDR_CH_OUT, sync, BER per point; jitter-tolerance table) with a GoogleTest. It has no golden scenario, because the prototype has no counterpart.
  - 3.7: X-1…X-4 and the four bring-ups and the board wizard from the Procedures group (procedure runner, summary result).
- **Skins:** Windows 3.11 (navy title bars, centred titles, system box, ▼ / ▲ boxes, frame with corner notches, bevel buttons with the heavy default border, cross checkboxes, pixel radio buttons, group boxes, white-on-navy highlighted list and menu items, own 16-colour icons) and modern; switched at run time (Options → Skin / Scale, integer scales 100–400 %), applied after the frame because the font atlas is locked during one.
- **Skin review:** `afeui_shots` renders 10 scripted scenes (both skins, scale 1 and 2, every block window, console, log, dashboard, capture viewer, result plots, a dialog) with a CPU rasterizer (fixed point, top-left fill rule, bilinear texture sampling like D3D11) to PNG and compares them with `win/afeui/shots/`. The scenes run emulated boards with the synchronous worker, so the pixels are deterministic: Release and ASan / UBSan builds give identical files. `run_checks.sh` runs the compare; `--update` accepts a reviewed change.
- **Tests added:** `afeui_tests` (threaded worker: connect, polling, job order, error reporting, Cancel of a waiting job, shutdown while busy; clean under ASan / UBSan and ThreadSanitizer), the D10 core test (42 core tests in all), the screenshot compare.
- **Fixed on the way:** stale font pointer when a new ImGui context gets its atlas at the old address (crash in the second scene of a run); `InputInt` with `EnterReturnsTrue` (asserts in ImGui 1.91.9: number fields are now committed on Enter or − / +); skin change from the menu inside a frame; f_vco in the expert dividers ignored the CDCM ÷2.
- **Not verified in this environment (no Windows toolchain):** `afebench.exe` (`platform/main_win32.cpp`: Win32 window, D3D11 with WARP fallback, per-monitor DPI, `WM_DPICHANGED` → nearest integer scale, native open / save dialogs, settings in `%APPDATA%\AFE Test Bench`, results in `Documents\AFE Test Bench\results`, `shared\` copied next to the exe) and the MSVC `/W4 /WX` build of `afeui`. Both need the first Windows build before S7.
- **Left for later phases:** the language switch and RU texts, the WinHelp-style help viewer and HTML reports (S6, done: 11.5); the scope module (S8). The FTDI latency timer is shown only as a hint: reading its value from the registry is not done.

### 11.5 S6 result

- **Localization (section 7):** `afe::Lang` (`win/afecore/.../lang.hpp`) loads `shared/lang/<code>.json` (`texts`, `plural` rule, `decimal` separator, `name`); `tr(key, {args})`, `tr_n` (plural forms one / few / many / other), `{0}` / `{1:.3f}` / `{0:g}` placeholders; missing keys fall back to English and are written once into the session logs (`log.no_translation`). Options → Language switches at run time (after the frame, like the skin) and is stored in the settings. The UI formats floats with the language's decimal separator (`ui::fmt`); files, CSV / JSON and the log export stay invariant (`ui::cfmt`); numeric input accepts both separators.
  - **Data texts** are translated by their English text (`Lang::tx`): limit descriptions (`limit.<key>`) and procedure texts (`proc.<procedure>.<step>.title / text / confirm / m.<limit>`) by keys made from the YAML ids, the texts made by afecore (result titles, notes, verdict labels, operator prompts) by `core.*` patterns with placeholders, generic `core.fmt.*` patterns whose captures are translated again. A text without a word to translate (register names, values, units) passes unchanged.
  - **Not translated on purpose:** register and field names, derived-value and data-column names, the limits' document references (`src`), the licence lines in About.
  - **`shared/check_lang.py`** (in `run_checks.sh`): every `tr` key and `// tr-keys:` list in `win/` exists in English, no unused key, every language has every key (UI, `limit.*`, `proc.*`, `core.*`) with the same placeholders and plural forms, every text afecore produces (`note`, `confirm`, `result`, `judge`, `add_verdict`, ... harvested from the sources) matches a `core.*` pattern, UTF-8, the same help pages in every language. It prints the key to add for a new text.
  - **Pseudo-language** `qps` (Options → Language): accented, bracketed and about 30 % longer. It found the fixed 70 px label column of the TX and CDR windows (now as wide as the longest label).
- **Procedure runner (Q1, `ui/runner.cpp`):** the steps of a procedure with status and verdict; detail pane with the step text, operator check, action, manual readings with their limits, verdicts, notes and results; Run remaining / from selected, Repeat, Skip, Pause (after the current step), New run, Open run (continues a saved run), Save, Report, operator note per step. The run is saved after each step in `<results>/runs`. The bring-up buttons and the Procedures group open it.
- **Reports (Q3, `afe::report`, `afereport`):** one self-contained HTML file per report in the chosen language beside its JSON (`<name>.<code>.html`), inline CSS with A4 print rules: run report (summary, step table with verdicts / readings / notes / operator notes, then each result), result report (verdicts, derived values, notes, SVG plots, folded data table), the Y9 two-board report (boards, cable, test table per direction, interlock events, every test). Report buttons in the runner and result windows; `afereport --lang en|ru|qps [-o out.html] file.json...` on the command line.
- **Calibration database (Q4):** `Calibration::remove`, `entries`, `history`; the Calibration window (`ui/calib.cpp`) lists values with source and time, edits (source `operator`) and removes them, shows the history and applies them: `afe::apply_calibration` writes V_SQ / V_DISC codes, TAP_S, PLL VTUNE, CDR V_A and IDELAY centre into the blocks (result "Q4 calibrated defaults"). The RX trip conversions read the DB directly, as before.
- **Help:** WinHelp-style viewer (`ui/help.cpp`: Contents / Back, green underlined jumps, a Markdown subset), F1 and Help → Contents; eight pages per language in `shared/lang/<code>/help/` (connection, windows, procedures, reports, calibration, two-board tests, language). It follows a language switch.
- **Tests added:** `test_lang.cpp` (7: loading, fallback, plurals, placeholders, number format, pseudo-language, the shipped files), `test_report.cpp` (4: board bring-up run in EN and RU, pseudo-language and a single result, Y9 two-board report in both languages, SVG axes with the decimal comma). Each report test requires no missing text, no English fallback and no unfilled placeholder. Shots: `runner_311`, `calib_ru` (with the help viewer), `tx_ru`, `main_qps`.
- **Fixed on the way:** help text lost the space between a bold / code span and the next word; `localize_numbers` turned `v1.2` into `v1,2`.
- **First MSVC build (2026-12-01):** compiled with Visual Studio 2022 Build Tools (17.14, `/W4 /WX`) after fixes for `<windows.h>` macros (`near` / `far` in `bench.cpp`: the SetupAPI port list moved to `ports.cpp`), signed / unsigned and narrowing warnings, an unreferenced `catch` variable, `ButtonBehavior` out-flags seen as uninitialized, and `fopen`. **Crash fixed:** opening a window from a desktop icon could crash `afebench.exe`: `App::frame` iterated `windows` with a range-for while a window body (the icons of `group:main`) appended to it, so a reallocation left the loop on freed memory. The loop now indexes over the windows present at the start of the frame; `afeui_tests` (`Headless.WindowsOpenedFromAWindowBody`) reproduces the old heap-use-after-free under ASan.
- **Debug action log** (`app/actionlog.*`): `afebench.exe --debug`, a Debug build or Options → "Record user actions (debug)" writes `%APPDATA%\AFE Test Bench\logs\actions_*.log`: windows opened / focused / closed, clicks on buttons, menu items, checkboxes, radio buttons, list rows and icons (hooked once in the skin widgets), board jobs (start / end / error), link changes, language and skin changes; one flushed line each with time, frame and the window whose body ran. On Windows an unhandled exception adds a `CRASH` line (code, module+offset) and a minidump; an uncaught C++ exception its `what()`. Thread-safe (tested under TSan with two board threads).
- **Program icon** (`win/afeui/res/`): `afebench.ico` (16 to 256 px, own drawing by `make_icon.py`, checked in `run_checks.sh`) is linked through `afebench.rc` and set as the large and small icon of the window class; before, `main_win32.cpp` used the stock Windows icon. Not yet compiled with MSVC.

### 11.6 S8, Python part

- **`proto/afebench/scope/`** (needs numpy; the rest of the prototype does not): `waveform.py` (CSV import with vendor headers, ngspice import, deskew, sin(x)/x interpolation), `hs.py` (clock recovery per packet, eye, mask test, E5), `fsls.py` (E6), `draw.py` (eye SVG with embedded density PNG), `synth.py` (test signals, scope front-end model), `study.py` (scope comparison), `driver.py` (`IScope`; waveforms from files, from a folder, simulated), `tek.py` + `vxi11.py` (E2), `runs.py` (E7, E8).
- **CLI:** `afebench_cli.py scope hs | fsls | compare | study` (files) and `PORT scope-run eye | amp | lead | fs | ls` (runs). `--load 50` corrects the level when 50 Ω inputs are the far-end load (factor 0.95, with the 45 Ω near-end termination on); `--bw` marks results below 2.5 GHz as indicative (SR15).
- **Masks:** `shared/scope/usb_hs_masks.json`. Only the hexagon and ±525 mV line of template 1 agree with another document in the repository (the eye figure of tx_board.md). **Templates 2–4 and the second peak level still have to be compared with USB 2.0 §7.1.2.2**; results for 2–4 carry a note until `confirmed` is filled in.
- **Acceptance so far** (`tests/test_scope.py`, 28 tests): synthetic HS / FS / LS signals of known parameters; the SPICE waveforms of the transmitter give the values of `Transmitter/sim` (HS rise within 5 ps, jitter within 5 ps, level within 2 mV; FS / LS edges within 3 %, FS fall 4 % because of a different level definition, see `fsls.py`). The SPICE tests are skipped where the uncommitted `wave.txt` files are missing.
- **Scope study** (near-end SPICE eye, true rise 595 ps, 8 acquisitions, Gaussian front end, 2 mV rms noise, no probe or fixture; a model, not a measurement):

| Scope | Rise reads | Eye height | Jitter p-p | Margin to template 1 |
|---|---|---|---|---|
| ideal | 595 ps | 730 mV | 83 ps | 13.7 % |
| **TDS7404** (4 GHz, 10 GS/s), 50 Ω inputs | 609 ps | 719 mV | 91 ps | 12.3 % |
| TDS7404 + TCA-1MEG (500 MHz) | 916 ps | 705 mV | 95 ps | 12.2 % |
| DSO9254A, DPO7254 (2.5 GHz, 20 GS/s) | 611 ps | 719 mV | 91 ps | 12.9 % |
| DSO9104A (1 GHz, 20 GS/s) | 645 ps | 714 mV | 92 ps | 12.6 % |
| DPO7104 (1 GHz, 10 GS/s) | 693 ps | 713 mV | 90 ps | 12.1 % |
| MDO34 1 GHz (5 GS/s) | 741 ps | 709 mV | 95 ps | 12.3 % |
| MDO34 500 MHz (2.5 GS/s) | 1062 ps | 695 mV | 111 ps | 9.2 % |
| MDO34 350 MHz (2.5 GS/s) | 1256 ps | 645 mV | 109 ps | 1.0 % |

  The rise time is the sensitive value. Its limit is a minimum (500 ps), so a slow scope **hides** a violation: a 400 ps edge reads as a pass on the 1 GHz MDO34 and as a fail on the DSO9254A (tested).
- **E7 (`runs.py`):** eye at the present settings; eye per TX_AMP (code nearest 400 mV, mV per DAC code into the calibration DB); per TX_LEAD / TX_LAG (measured J lead and EOP length in bits); per termination combination of two boards (`runs.term_sweep`, high-impedance probe only, Python call, no CLI command yet); FS / LS run. Every run restores the registers it changed and stops the TX, also after an error. Without E2 the runs already work with **any scope** through `--folder DIR`: the operator saves each acquisition as CSV, the program takes the new file. On the emulator a simulated scope answers; it draws the HS packet from the emulated level, lead and lag, but its edge time and jitter are constants, so it tests the software, not the transmitter.
- **E8:** `scope compare` (table, differences to the first eye, two-colour overlay SVG); `runs.compare(..., digital=)` adds the jitter of the digital eye (X12).
- **E2 (2026-12-03), TDS7404:** `vxi11.py` (VXI-11 client, standard library only) and `tek.py` (`TekTDS`: setup for HS / FS / LS, single acquisition, `CURVe?` download); CLI `scope-run ... --tek HOST [--tek-device inst0] [--tek-channels 1 2]`. Real-time sampling is forced; no trigger, a too low rate, a too short record, clipping and FS / LS on 50 Ω inputs are errors. Commands from the TDS7000 online programmer manual. Tested only against a simulated instrument (`tests/test_scope_tek.py`), **not yet on the scope**. On the scope the server is switched on in Utilities → LAN Server Status.
- **Open in S8:** the first run of E2 on the TDS7404 (port mapper lookup, VXI-11 device name, probe ID strings), screenshots, the Tektronix `.wfm` import (CSV works), the C++ port `afescope` and its window, eye images in the HTML report.

Total for v1.0: about **22–25 pw** (two-board support +2.5 pw, oscilloscope module +3 pw, longer bring-up).

Critical path: the PCB arrival → S3. S0–S2b should be finished before the boards are assembled. S8 runs in parallel to S4–S6; only the test of its live driver (E2) waits for the scope.

---

## 12 Risks

| ID | Risk | Mitigation |
|---|---|---|
| SR1 | Slow polling from the USB-UART latency (CH340: a few ms, not adjustable) | Batching (4.2.1); C7 measures the round trip; the poll rate adapts |
| SR2 | Blocks can only be selected with the switches; cross-block tests are tedious | Guided switching (C4) + shadow state (C5); FW-1 |
| SR3 | No write acknowledge / a frame cut on unplug | Read-back verification; whole frames per `WriteFile`; resync (4.2.6); FW-3 |
| SR4 | Register maps of the FPGA and the software drift apart | One YAML, checked against the RTL behaviour by `check_regmap.py` + generated code; FW-2 version check |
| SR5 | A wrong setting stresses the hardware (TX DAC override far above nominal, a long chirp into a host) | Default clamps on the documented ranges; an expert mode with a confirmation dialog for the full range |
| SR6 | Many key measurements need instruments the program cannot read | Guided [M] steps with limits and records; S8 instrument control |
| SR7 | Font / asset licensing of the "Windows 3.11" look | Own icons; licensed or own bitmap font; no Microsoft assets |
| SR8 | The emulator differs from the real board, so tests pass in CI but fail on the bench | S3 updates the emulator with measured curves; golden transcripts come from the real board |
| SR9 | Hardware changes after the first boards (BOM values, FPGA registers) | Data-driven limits and register maps; the procedures depend only on the field names |
| SR10 | 5 V I/O of a CH340 module damages the Zynq bank 13 pins | Set the module to 3.3 V and measure before connecting; connect only TXD, RXD, GND (section 1.3) |
| SR11 | Floating `uart_rxd` while the adapter is unplugged writes random registers | FW-6; keep the adapter plugged in; C12 integrity check after every reconnect |
| SR12 | CH340 drops bytes in the 32 KB dump (no flow control, small buffers) | Chunked dump with re-read and the optional verified dump (4.2.5); measured in S3; FW-7 |
| SR13 | The two CH340 adapters swap COM numbers or USB ports | Mapping by USB location path, warning on change, identify step (C11); the board serial in every result |
| SR14 | Both boards drive the line at once (wrong switch, a test aborted mid-way) | TX interlock in the session; on abort, every TX is set idle first; the emulator flags two talkers |
| SR15 | The scope's bandwidth is too low for a meaningful HS eye | Bandwidth requirements in 3.10; the report states the scope's bandwidth and marks results below 2.5 GHz as indicative |
| SR16 | The squelch calibration (X-2) needs 100–150 mV. TX_AMP reaches only 320–470 mV even with both terminations, so X-2 uses TX DAC override codes of about 150–225 (V_CTL 75–110 mV). The HS current source may not be linear that low. | S3: measure the amplitude at those codes with the scope ([M] reading in X-2, which replaces the nominal value); otherwise use an attenuator or an external source of known amplitude |
| SR17 | The TX and the capture may share one FPGA clock. The RX_OUT edges would then be phase-locked to the 0.52 ns sample grid, the interleave skew estimate would be meaningless, and the X12 eye would show only the grid. | S3 checks the edge spread in a capture. Without it, the tap sweep uses the decode error count alone (already the first criterion), and the digital eye is marked indicative |
| SR18 | RX_OUT at FS / LS: the RX comparator is built for HS levels. With the 3.3 V FS swing it may saturate or slow down, and with SE0 (both lines low, 0 V differential) its output is undefined, not K as the FS decoder assumes. | S3: capture FS packets from the other board (Y6) and look at the raw stream. If SE0 toggles or reads J, the decoder ends the packet at the last valid bit plus a stuffing check, with FS EOP detection from TX STATUS RXDP / RXDM only as a static check |
| SR19 | Two ZedBoards have independent 100 MHz oscillators: up to ±50 ppm each, so ±100 ppm between them, inside the CDR's pull range. A board whose CLK_RX calibration (D5) drifted by more than its lock range would fail Y2 although it passes D7 on its own pattern. | Y2 reports CLK_RX against 480 MHz and judges it against ±500 ppm. The Y8 soak logs it per interval, and D5 should be rerun on both boards before the cable tests |

---

## 13 Decisions

Confirmed (2026-11-30):

1. UI technology: **Dear ImGui + ImPlot** (6.1).
2. Initial languages: **EN + RU**; others are added as language files.
3. FPGA extensions as proposed: **FW-6 before the first bring-up**, FW-1 before the cross-block tests on one board (X-2 in particular).
4. Installer: **Inno Setup, per user**; code signing not required for now.

Bench setup (from the user, 2026-11-30):

- Two ZedBoards with two AFE boards, linked by a USB-C ↔ USB-C cable, controlled from one PC.
- CH340 USB-UART adapters (921600 Bd) on PMOD JA.
- The oscilloscope is a Tektronix TDS7404 on the LAN (section 3.10); the probes / adapters are still to be confirmed.

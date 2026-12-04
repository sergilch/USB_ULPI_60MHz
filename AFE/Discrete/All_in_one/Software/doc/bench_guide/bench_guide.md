# AFE Test Bench: operator guide (draft)

Draft 0.1, 2026-12-03. For the discrete all-in-one USB 2.0 AFE board on a ZedBoard, the AFE Test Bench software and the Tektronix TDS7404 oscilloscope.

> **Draft status.** The boards have not been brought up yet (phase S3), and the oscilloscope driver has only been tested against a simulated instrument. Steps marked **(to confirm)** must be checked on the real bench. Section 12 lists every open point.

## 1 What this guide covers

This guide is for the person who sets up the bench and runs the tests. It covers:

- what to connect, and in which order;
- how to power up the boards and load the FPGA;
- how to use the PC software (the Windows program and the Python command line);
- the test sequence, from one board on its own to two boards on a cable;
- the oscilloscope: probes, connections and automated eye measurements;
- where the results go, and what to do when something fails.

The design details are in the repository: `AFE/Discrete/All_in_one/README.md` (board and FPGA) and `Software/SOFTWARE_PLAN.md` (software, functions, limits).

## 2 What you need

| Item | Qty | Notes |
|---|---|---|
| All-in-one AFE board | 2 | Board A and board B. One board is enough for the single-board bring-up |
| Digilent ZedBoard Rev D (XC7Z020-2) | 2 | One per AFE board, with its 12 V power supply |
| CH340 USB-UART adapter | 2 | **Must be set to 3.3 V I/O.** Three jumper wires each |
| USB-C ↔ USB-C cable | 1 | Passive USB 2.0 cable, about 1 m. Only for the two-board tests |
| PC | 1 | Windows 10/11 x64. Three free USB ports (2 × CH340, 1 × JTAG), Ethernet for the scope |
| Tektronix TDS7404 | 1 | With an Ethernet cable to the PC (or a switch) |
| P7350 differential probe | 2 | HS on the live link (D+ − D− on one channel). One is enough; the second for the other board or as a spare |
| P6243 active probe | 2 | One per wire (D+, D−), for FS / LS. Plugs into the scope through a TCA-BNC |
| TCA-BNC adapter | 2 | For the P6243, or as 50 Ω BNC inputs for the HS eye through the fixture |
| USB-C → SMA test fixture + 2 matched SMA–BNC cables | 1 | For the HS eye at the connector |
| FS / LS load fixture | 1 | 50 pF per wire (LS: up to 600 pF), see the TX bring-up steps |
| Digital multimeter | 1 | Rails, bias and level readings |
| ESD mat and wrist strap | — | The RF transistors and active probes are ESD-sensitive |

## 3 Bench overview

![Figure 1: The bench. One PC drives two ZedBoards over CH340 adapters and the scope over Ethernet. The two AFE boards are linked by a USB-C cable.](img/fig1_bench.png)

- Each AFE board sits on its own ZedBoard. The PC reaches each ZedBoard through its own CH340 adapter (a COM port).
- The FPGA talks to one block of the AFE board at a time: **TX, RX, PLL or CDR**. The software selects the block over the serial link. With an older bitstream it asks you to set the switches **SW1:SW0** instead (00 TX, 01 RX, 10 PLL, 11 CDR).
- The USB-C cable carries only D+, D− and GND. Neither board supplies VBUS, so a VBUS reading of 0 is normal.

![Figure 2: The AFE board (PCB preview, top view). J102 is the only USB port. The SMA connectors of the PLL are along the top edge, those of the CDR along the bottom edge.](img/fig3_board.png)

## 4 Prepare each ZedBoard

Do this with **all power off**.

1. **Set VADJ to 2.5 V** with jumper **J18** on the ZedBoard. The FPGA's LVDS outputs need 2.5 V; the 3.3 V position is wrong for this board.
2. **Set the boot-mode jumpers to JTAG** (the FPGA design is loaded over JTAG; there is no software on the ARM processor). **(to confirm)** Jumper names and positions: see the ZedBoard Hardware User's Guide.
3. **Mount the AFE board** on the ZedBoard's FMC LPC connector. J1 is on the underside of the AFE board. Press it down evenly and fit the stand-offs.
4. **Wire the CH340 adapter to PMOD JA** as in Figure 3:
   - JA2 (FPGA TXD) → adapter RXD
   - JA3 (FPGA RXD) ← adapter TXD
   - JA5 (or JA11) → adapter GND
   - **Do not connect** the adapter's VCC or the PMOD 3.3 V pins (JA6 / JA12). The adapter is powered from USB.
5. **Check the adapter's I/O level before you connect it.** Many CH340 modules have a 5 V / 3.3 V jumper and are shipped set to 5 V. Plug the adapter into the PC on its own and measure its TXD pin against GND: it must idle at about 3.3 V, not 5 V. A 5 V signal on JA3 exceeds the FPGA's limits.
6. Label the boards and their adapters **A** and **B**, and plug each adapter into the same PC USB port every time. The software recognises the adapters by their USB port, because CH340 adapters have no serial number.

![Figure 3: CH340 wiring to PMOD JA. Only three wires: TXD, RXD and GND.](img/fig2_ch340.png)

## 5 Power up and load the FPGA

1. Connect the ZedBoard's JTAG micro-USB port to the PC, then switch the 12 V supply on.
2. Load the bitstream `fpga/build/aio_fpga_top.bit` with the Vivado Hardware Manager (Open target → Program device). To build it: `cd AFE/Discrete/All_in_one/fpga && vivado -mode batch -source build_vivado.tcl`.
3. Check the LEDs:

| LED | Meaning | Expected after loading |
|---|---|---|
| LD0 | MMCM locked | **on** |
| LD1 | TX active | off |
| LD2 | RX squelch / armed | — |
| LD3 | PLL lock | on once the PLL is enabled |
| LD4 | CDR CLK_RX alive | on once the CDR is enabled |
| LD5 | CDR packets OK | — |
| LD7:LD6 | Selected block | follows SW1:SW0 or the software |

**BTNC** resets the FPGA design. After a reset or a reload, the software compares the registers with what it wrote before and warns about differences.

## 6 Install the software

**Windows program (AFE Test Bench, afebench.exe).** Build it with Visual Studio 2022 as described in `Software/instruction.txt`, or copy a built folder (the exe with `shared\` and `LICENSES.md` beside it). Settings are stored in `%APPDATA%\AFE Test Bench`, results in `Documents\AFE Test Bench\results`.

**Python command line (needed for the oscilloscope).** The scope functions exist only in the Python prototype so far.

```
pip install pyserial pyyaml numpy
cd AFE\Discrete\All_in_one\Software\proto
python afebench_cli.py --help
```

**CH340 driver.** Windows usually installs it on its own (WCH CH341SER). The adapter then appears as a COM port in the Device Manager.

**Practise without hardware.** Both the program and the command line have a built-in board emulator. In the program choose **Emulator** in the connect dialog; on the command line use the port name `emu`, for example `python afebench_cli.py emu proc board_bringup`.

## 7 Use the software

### 7.1 Connect a board

1. Start `afebench.exe`. Choose **Board → Connect board A...**.
2. Choose the CH340's COM port (921600 Bd is the default) and enter the **board serial**, the label written on the board (for example `AIO-001`). Results and calibration values are filed under this name.
3. Open the **Dashboard** from the Main group. It shows the link state, the round-trip time and the error counters. Run the **link check**.
4. Click **Identify**: the TX LED (LD1) of that board blinks, so you can check that the COM port belongs to the board you think it does.
5. Repeat for board B with **Connect board B...**.

On the command line, store the roles once and use the name `map` afterwards:

```
python afebench_cli.py boards assign A COM7 --serial AIO-001
python afebench_cli.py boards assign B COM9 --serial AIO-002
python afebench_cli.py boards
python afebench_cli.py map identify B
```

![Figure 4: The main window with the Main and Procedures groups and the TX block window (modern skin).](img/ui_main_tx.png)

### 7.2 Windows you will use

| Window | Use |
|---|---|
| TX, RX, PLL, CDR | Controls and live status of one block. Values of a block that is not selected are greyed, with their age |
| Functions | Every measurement of a block with its parameters. The result opens in a result window (verdicts, values, plot) |
| Procedures | Step-by-step bring-up lists with a runner (section 7.3) |
| Calibration | The stored calibration values of the board; **Apply calibrated defaults** writes them to the blocks |
| Capture | RX captures: waveform, decoded packets, digital eye |
| Console | Expert: registers by field, raw commands, watch list |
| Log | Every transaction on the serial link |

Press **F1** for the built-in help. **Options → Language** switches between English and Russian.

![Figure 5: A function's parameter dialog (squelch sweep). Empty fields take the default value.](img/ui_function_dialog.png)

### 7.3 Run a procedure

A procedure is a checklist that the program runs step by step. Automatic steps run on their own. Manual steps ask you to do something (fit a part, set a switch) or to enter a reading (a value with its unit, judged against the limit shown).

![Figure 6: The procedure runner. Steps on the left, the selected step with its instructions, readings and verdicts on the right.](img/ui_runner.png)

- **Run remaining** runs every step not yet run. **Run from selected**, **Repeat step** and **Skip step** do what they say.
- **Pause** stops after the current step. The run is saved after every step, so it can be continued later with **Open run...**.
- Write remarks into **Operator note**; they appear in the report.
- **Report** writes an HTML report of the run that you can print or send.

## 8 Test sequence

![Figure 7: The order of work.](img/fig4_sequence.png)

### 8.1 One board at a time

Run the bring-up procedures for each board, in this order. **Board wizard** in the Procedures group runs all four and then the cross-block tests (X-5).

| Order | Procedure | What it checks | Manual work during the run |
|---|---|---|---|
| 1 | TX bring-up (T9) | ID and clock lock, register reset values, bias, amplitude table, HS static levels (Test_J / Test_K), driver disable, HS eye, chirp, FS / LS edges, pull-ups | DMM readings; fit the 45 Ω host load R134 / R135 (or connect the far end) for the HS levels; scope readings; fit the FS / LS fixtures |
| 2 | RX bring-up (X11) | Rails and bias, ID, DAC defaults, squelch / disconnect calibration (X-2), capture and decode (X-1), RX disable | Remove R134 / R135 and unplug the USB-C cable for X-2 |
| 3 | PLL bring-up (P10) | Rails, lock, VCO tuning curve, lock time, references, restart, stability | Phase noise and spurs on a spectrum analyser (manual readings) |
| 4 | CDR bring-up (D11) | Rails and ECL current, CLK_RX, coarse and V_A tuning, packet lock, PRBS7 BER, bathtub | External data on J402 / J403 for D10 (optional) |
| 5 | Cross-block (X-3, X-4) | TX → RX → CDR on the board, PLL → CDR coarse tuning | — |

After the procedures, open **Calibration** and click **Apply calibrated defaults**. The command-line equivalent of the whole list is:

```
python afebench_cli.py COM7 --serial AIO-001 proc board_bringup
```

### 8.2 Two boards on the cable

Connect the two USB-C receptacles (J102) with the USB-C cable. Before one board transmits, the software switches the other board's transmitter off (TX interlock), so only one board drives the line.

| Test | What it checks |
|---|---|
| Y1 | HS capture over the cable |
| Y2 | HS clock and data recovery (CDR) over the cable |
| Y3 | Squelch trip at the far end (cable loss) |
| Y4 | All four termination combinations |
| Y5 / Y6 | FS / LS attach, line state and packets |
| Y7 | Device chirp |
| Y8 | Long-run soak (hours; run on its own) |
| Y9 | Y1–Y7 in both directions, one report |

```
python afebench_cli.py map --cable-name "USB-C 1 m" cable all
```

## 9 Oscilloscope measurements

### 9.1 Probes and adapters

The TDS7404 has only 50 Ω inputs (TekConnect). What you plug in decides what you can measure:

| Probe / adapter | Input | Bandwidth | Use |
|---|---|---|---|
| P7350 (differential) | high impedance, differential | 5 GHz (scope: 4 GHz) | HS on the live link: one probe across D+ and D−, `--tek-diff CH`. No common mode, **not for FS / LS** |
| P6243 on TCA-BNC (one per wire) | 1 MΩ, about 1 pF | 1 GHz | FS / LS. HS through it works, but edges and mask are indicative only |
| TCA-BNC alone | 50 Ω | 4 GHz **(to confirm)** | HS eye through the USB-C → SMA fixture (SMA–BNC cables). **Never FS / LS** |

Default wiring: **CH1 = D+ and CH2 = D− (P6243), CH3 = P7350**. FS / LS use CH1 and CH2; with `--tek-diff 3` the HS runs use CH3 alone, the other channels off. Probe figures are from memory and are to be checked against the datasheets when the probes arrive.

### 9.2 Prepare the scope

1. Switch the scope on and let it warm up for about 20 minutes. Run **Signal Path Compensation** (Utilities → Instrument Calibration) with nothing connected to the inputs.
2. Give the scope a fixed IP address in its Windows network settings, in the same network as the PC. Check it with `ping`.
3. On the scope, open **Utilities → LAN Server Status** and switch the server **on**. The software talks to it over VXI-11.
4. Connect the TCA-BNC adapters with the P6243 to CH1 (D+) and CH2 (D−), the P7350 to CH3. For connection A, use the TCA-BNC adapters without probes and cables of equal length; a length difference shows up as skew between D+ and D−.
5. **Close the board in the Windows program** (Board → Disconnect) before you use the command line on the same COM port: a COM port can be open in only one program.

> **Input limits of the TDS7404 (50 Ω):** under 1 V RMS at settings below 100 mV/div, under 5 V RMS at 100 mV/div and above. FS / LS signals (3.3 V) must never reach a 50 Ω input. The software refuses an FS / LS run when it is told, or the scope reports, that the inputs are 50 Ω.

### 9.3 Connections

![Figure 8: The three ways to connect the scope. A: HS eye at the connector. B: HS on the live link. C: FS / LS.](img/fig5_scope.png)

**A. HS eye at the connector** (TCA-BNC on CH1 / CH2, no probes). Board A transmits into the fixture; the scope's 50 Ω inputs are the far-end load. Board A's termination stays on (the preset does this). Do not fit R134 / R135 at the same time.

```
python afebench_cli.py COM7 --serial AIO-001 scope-run eye --tek 192.168.1.50 --load 50 --bw 4e9 --svg eyeA.svg
python afebench_cli.py COM7 --serial AIO-001 scope-run amp --tek 192.168.1.50 --load 50 --bw 4e9
python afebench_cli.py COM7 --serial AIO-001 scope-run lead --tek 192.168.1.50 --load 50 --bw 4e9
```

`eye` measures the eye at the present settings, `amp` steps the amplitude (TX_AMP) and stores mV per DAC code in the calibration, `lead` steps the packet lead and lag. `--load 50` corrects the levels from the 50 Ω scope inputs to the nominal 45 Ω load.

**B. HS on the live link** (P7350 on CH3). Board A transmits to board B over the cable; the P7350 tips touch D+ and D− at board B's connector. No `--load`:

```
python afebench_cli.py COM7 --serial AIO-001 scope-run eye --tek 192.168.1.50 --tek-diff 3 --bw 4e9 --svg eye_link.svg
```

Without `--tek-diff` the eye is taken from the two P6243 (single-ended, 1 GHz): indicative only, but with the crossing common mode.

**C. FS / LS** (2 × P6243 on TCA-BNC; never the bare 50 Ω TCA-BNC, never the P7350). Fit the FS / LS load fixture first:

```
python afebench_cli.py COM7 --serial AIO-001 scope-run fs --tek 192.168.1.50
python afebench_cli.py COM7 --serial AIO-001 scope-run ls --tek 192.168.1.50
```

Use `--tek-channels 2 4` when D+ and D− are on other channels, and `--tek-device NAME` if the scope's VXI-11 device is not called `inst0`.

### 9.4 Reading the results

![Figure 9: An HS eye as the software draws it (here from the emulator). The red hexagon is the USB 2.0 template 1 mask; no trace may enter it. The dashed lines are the peak limits.](img/fig6_eye_example.png)

The run prints a summary and saves a result (JSON + CSV) with verdicts against the USB 2.0 limits: J / K levels, rise and fall times, eye height and width, jitter, mask hits and mask margin. Results measured with less than 2.5 GHz of scope + probe bandwidth are marked as indicative.

**Without the live link** (for example before the LAN is set up), save each acquisition on the scope as CSV and analyse the files:

```
python afebench_cli.py scope hs eye1.csv eye2.csv --load 50 --bw 4e9 --svg eye.svg
python afebench_cli.py scope fsls fs.csv --speed FS
python afebench_cli.py COM7 scope-run eye --folder D:\scope_csv
```

With `--folder`, the program asks you to acquire, waits for a new CSV in that folder and takes it.

## 10 Results and reports

| What | Where |
|---|---|
| Results of the Windows program | `Documents\AFE Test Bench\results` |
| Results of the command line | `results\` beside the script, or the folder given with `--out` |
| Procedure runs (resumable) | `results\runs` |
| Calibration database, per board | `results\calib\<board serial>.json` |
| Reports | HTML beside each JSON (`<name>.en.html`); **Report** buttons, or `afereport --lang en file.json` |

Keep the results folder together with the board serial numbers; the reports refer to them.

## 11 Troubleshooting

| Symptom | Check |
|---|---|
| No COM port | CH340 driver installed? Another program holding the port? Try another USB cable |
| Link check fails or times out | TXD / RXD crossed correctly (JA2 → RXD, TXD → JA3)? Common GND? Bitstream loaded (LD0 on)? |
| Wrong block answers | With an older bitstream, set SW1:SW0 as the prompt asks and wait until LD7:LD6 change |
| Random register changes | The CH340 was unplugged while the FPGA ran with an old bitstream (no pull-up on JA3). Keep it plugged in; reload |
| Identify blinks the wrong board | The adapters were swapped between USB ports. Run `boards assign` again |
| `scope: cannot connect` | Scope IP, network cable, LAN Server switched on? Try `--tek-device` with another name **(to confirm on the scope)** |
| `scope: no trigger` | Is the TX running? Probes on the right channels? D+ on the first channel given |
| `scope: ... clipped` | Signal larger than the screen: check the probe type and the TX amplitude |
| `scope: ... offset` | The probe or adapter does not accept the offset the software needs (FS / LS). Use the P6243 |
| FS / LS refused | The software saw 50 Ω inputs. Use high-impedance probes |
| HS eye results marked indicative | Bandwidth under 2.5 GHz (the P6243: 1 GHz). Use the P7350 (`--tek-diff`) or connection A |

## 12 Open points of this draft

- The bring-up on the real boards (S3) has not been done. Limits and step texts may change with the first results.
- The oscilloscope driver has not run on the TDS7404 yet: port lookup, VXI-11 device name and probe identification are to be confirmed.
- The probes (2 × P7350, 2 × P6243, 2 × TCA-BNC) have not arrived. Their data in section 9.1 is to be checked against the datasheets, and the probe names the scope reports are to be confirmed.
- The USB-C → SMA fixture and the FS / LS load fixture are not yet specified (part numbers, photos).
- ZedBoard jumper positions (boot mode) and the JTAG port are to be confirmed against the ZedBoard documentation.
- The last Vivado implementation run shows a hold-time violation on `clk_rx`. Check the timing report before relying on CDR results.
- The Windows program has no scope window yet; scope work uses the Python command line.
- Photos of the real bench should replace the drawings in Figures 1–3.

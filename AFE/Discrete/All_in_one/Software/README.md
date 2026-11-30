# AFE Test Bench: PC software for the all-in-one discrete AFE board

Windows 10/11 x64 application (C++20, Visual Studio 2022, Dear ImGui with a Windows 3.11-style skin, EN / RU) for testing one or two all-in-one AFE boards on ZedBoards over CH340 COM ports. It is prototyped in Python first. The full plan, functions and phases are in [`SOFTWARE_PLAN.md`](SOFTWARE_PLAN.md).

## Status

| Phase | State |
|---|---|
| S0 register maps, limits | **done**: `run_checks.sh` → CHECKS PASSED |
| S1 transport, protocol, drivers, emulator, CLI | **done**: emulator conformant with the RTL-checked operation lists |
| S2 functions, cross-block tests, procedures, results | **done**: every section-3 function runs from the CLI against the emulator; the full board procedure passes there; 110 prototype tests |
| FW-6 `uart_rxd` pull-up | XDC done (`../fpga/gen_xdc.py`); takes effect with the next bitstream |
| S2b two boards on a cable | **done**: TX interlock, port roles by USB location, cable model, Y1–Y9 against two emulated boards; 127 prototype tests |
| S3 bring-up… | open |

## Layout

| Path | Content |
|---|---|
| `regmap/aio_regmap.yaml` | **Single source** of the four register maps (TX `T`, RX `R`, PLL `P`, CDR `C`); the schema is in its header |
| `regmap/regmap_lib.py` | Loader and schema validation |
| `regmap/check_regmap.py` | Checks the YAML against the real `*_ctrl.v`: generated Icarus testbench, UART transactions, signature inputs (see its header) |
| `regmap/gen_regmap.py` | Writes `proto/afebench/regmap_gen.py` and `win/afecore/include/afe/regmap_gen.hpp` (`--check`: fail if out of date) |
| `regmap/test_regmap.py` | Tests: schema errors, generator, run-time wrapper, C++ header, RTL probe and the mutations it must catch |
| `proto/afebench/` | Python prototype: `regmap.py` (register maps at run time), `limits.py` (limits and verdicts) |
| `proto/afebench/transport.py` | Serial (pyserial), TCP, emulator (virtual clock, line timing), record / replay |
| `proto/afebench/protocol.py` | `Link`: guarded read batches, latched multi-byte order, verified writes, RMW without pulse bits, chunked / verified RX dump, resync, link check |
| `proto/afebench/blocks.py` | Typed TX / RX / PLL / CDR drivers with shadows and unit conversions; `driver_for`, `wait_for_block` |
| `proto/afebench/emulator/` | Emulated board: RTL-faithful register files, SW1:SW0 select with the quiet rule, line model, block behaviour models, sampled capture buffer (`capture.py`), fault injection, answers to manual readings (`truth.py`) |
| `proto/afebench/usb.py` | Packets as the FPGA builds them (Test_Packet ROM, PRBS7, tokens, CRC5 / CRC16), line coding; packet editor backend (T2) |
| `proto/afebench/rxdecode.py` | Capture decoder: port of `Receiver/host/rx_decode.py` (parity-tested), plus compare (X7), digital eye (X12), interleave skew |
| `proto/afebench/session.py` | One board: guided block switch (C4), drivers with shadows, operator (console / emulator / script), calibration |
| `proto/afebench/results.py` | Result (table, derived values, verdicts against the limits; JSON + CSV) and the calibration DB per board |
| `proto/afebench/sweeps.py`, `cross.py` | The automatic functions of plan section 3 (T3, T7, T8, X4–X10, P5–P9, D5–D9) and the cross-block tests X-1…X-4 |
| `proto/afebench/general.py` | Ports (C1), profiles (C8), reset / integrity checks (R5, C12), decoded session log (C9) |
| `proto/afebench/procedure.py` | Procedure runner (Q1): steps from `shared/procedures/`, per-step verdicts, resume |
| `proto/afebench_cli.py` | CLI: registers, functions (`run`), procedures (`proc`), profiles, captures, offline decoding, `serve-emu` |
| `proto/tests/` | Prototype tests: limits, transport, protocol with fault injection, emulator conformance, packets and decoder parity, functions on good and bad emulated boards, procedures, CLI |
| `proto/afebench/bench.py` | Two boards: roles A / B, TX interlock, identify, role map `boards.json` by USB location (C11) |
| `proto/afebench/cable.py` | Cable tests Y1–Y8 and the two-board report Y9 |
| `shared/procedures/` | Step lists of the bring-up procedures (T9, X11, P10, D11, board X-5) |
| `shared/limits/aio_limits.yaml` | Test limits with sources (board docs §10, USB3320 datasheet tables) |
| `win/afecore/include/afe/regmap_gen.hpp` | Generated C++ register map |
| `win/afecore/tests/regmap_static_test.cpp` | Compile-time checks of the generated header |

## Commands

```sh
./run_checks.sh                        # everything below; CHECKS PASSED / CHECKS FAILED
cd regmap && python3 check_regmap.py   # YAML vs RTL (all blocks; or: CDR PLL; -v: every transaction)
cd regmap && python3 gen_regmap.py     # regenerate after a YAML change (commit the outputs)
cd regmap && python3 -m unittest -v test_regmap
cd proto  && python3 -m unittest discover -s tests -t .
```

CLI (PORT = `COM7`, `/dev/ttyUSB0`, `tcp:HOST:PORT` or `emu[:SW]` for the built-in emulator):

```sh
cd proto
python3 afebench_cli.py COM7 id                                    # which block the switches select
python3 afebench_cli.py COM7 link-check                            # round trip, batch rate, read errors
python3 afebench_cli.py COM7 status | regs
python3 afebench_cli.py COM7 set CTRL.CDR_EN=1 CTRL.CSRC=DAC_B DACA=2650 --verify
python3 afebench_cli.py COM7 pulse CTRL.CLR
python3 afebench_cli.py COM7 raw "W 0D 02" "R 0D"
python3 afebench_cli.py COM7 --block RX capture -o cap.txt         # waits for SW1:SW0 = 01
python3 afebench_cli.py emu serve-emu --tcp 5555 --sw 3            # emulated board for other tools

python3 afebench_cli.py functions                                  # section-3 functions and their parameters
python3 afebench_cli.py COM7 --serial AIO-001 run P5 step=50       # one function -> results/P5_*.json + .csv
python3 afebench_cli.py COM7 --serial AIO-001 run X-2              # guided switches TX <-> RX
python3 afebench_cli.py COM7 --serial AIO-001 proc board_bringup   # the whole board, resumable (--resume)
python3 afebench_cli.py emu proc board_bringup                     # the same against the emulator
python3 afebench_cli.py decode cap.txt --expect test_packet        # offline: decode, compare, digital eye
python3 afebench_cli.py none tx-packet --token SETUP 0 0           # packet with CRC (with a PORT: loaded)

python3 afebench_cli.py boards assign A COM7 --serial AIO-001      # remember the adapter's USB location
python3 afebench_cli.py boards assign B COM9 --serial AIO-002
python3 afebench_cli.py boards                                     # roles, warnings if an adapter moved
python3 afebench_cli.py map identify B                             # B's TX LED blinks, line stays idle
python3 afebench_cli.py map cable Y1 --tx B                        # one cable test, B -> A
python3 afebench_cli.py map --cable-name "USB-C 1 m" cable all     # Y9: Y1-Y7 both directions, one report
python3 afebench_cli.py COM7 --peer COM9 cable Y4                  # without boards.json
python3 afebench_cli.py emu2 cable all --quick                     # two emulated boards on a 1 dB cable
```

On the bench, guided steps ask on the terminal ("Set SW1:SW0 = 01", manual readings with units; Enter skips, `q` cancels). With an `emu` port, the emulator answers them. Each `emu` command starts a fresh board; for state that lasts across commands use `serve-emu` and `tcp:127.0.0.1:5555`. Results go to `--out` (default `results/`, git-ignored), the calibration DB per board serial to `results/calib/`.

A real port needs `pyserial` (`pip install pyserial`).

The checks need `python3` with PyYAML; `iverilog` / `vvp` and `g++` are optional (those tests are skipped without them). Work files go to `build/` (git-ignored).

**After a change to a block controller** (`../../{Transmitter,Receiver,PLL,CDR}/fpga/rtl/*_ctrl.v`): run `check_regmap.py`. If it fails, update `aio_regmap.yaml` to the new behaviour, then run `gen_regmap.py` and `run_checks.sh`.

## Hardware notes (details in SOFTWARE_PLAN.md section 1.3)

- CH340 adapter on PMOD JA: JA2 (FPGA TXD) → adapter RXD, JA3 (FPGA RXD) ← adapter TXD, GND. **Set the adapter to 3.3 V I/O** and leave its VCC unconnected.
- Block select: SW1:SW0 = 00 TX, 01 RX, 10 PLL, 11 CDR. Register 00h returns T / R / P / C.
- 921600 Bd 8N1. `W addr data` (no reply), `R addr` → data, RX `D off n` → n 32-bit words.

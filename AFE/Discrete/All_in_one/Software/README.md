# AFE Test Bench: PC software for the all-in-one discrete AFE board

Windows 10/11 x64 application (C++20, Visual Studio 2022, Dear ImGui with a Windows 3.11-style skin, EN / RU) for testing one or two all-in-one AFE boards on ZedBoards over CH340 COM ports. It is prototyped in Python first. The full plan, functions and phases are in [`SOFTWARE_PLAN.md`](SOFTWARE_PLAN.md).

## Status

| Phase | State |
|---|---|
| S0 register maps, limits | **done**: `run_checks.sh` → CHECKS PASSED |
| FW-6 `uart_rxd` pull-up | XDC done (`../fpga/gen_xdc.py`); takes effect with the next bitstream |
| S1… | open |

## Layout

| Path | Content |
|---|---|
| `regmap/aio_regmap.yaml` | **Single source** of the four register maps (TX `T`, RX `R`, PLL `P`, CDR `C`); the schema is in its header |
| `regmap/regmap_lib.py` | Loader and schema validation |
| `regmap/check_regmap.py` | Checks the YAML against the real `*_ctrl.v`: generated Icarus testbench, UART transactions, signature inputs (see its header) |
| `regmap/gen_regmap.py` | Writes `proto/afebench/regmap_gen.py` and `win/afecore/include/afe/regmap_gen.hpp` (`--check`: fail if out of date) |
| `regmap/test_regmap.py` | Tests: schema errors, generator, run-time wrapper, C++ header, RTL probe and the mutations it must catch |
| `proto/afebench/` | Python prototype: `regmap.py` (register maps at run time), `limits.py` (limits and verdicts) |
| `proto/tests/` | Prototype tests |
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

The checks need `python3` with PyYAML; `iverilog` / `vvp` and `g++` are optional (those tests are skipped without them). Work files go to `build/` (git-ignored).

**After a change to a block controller** (`../../{Transmitter,Receiver,PLL,CDR}/fpga/rtl/*_ctrl.v`): run `check_regmap.py`. If it fails, update `aio_regmap.yaml` to the new behaviour, then run `gen_regmap.py` and `run_checks.sh`.

## Hardware notes (details in SOFTWARE_PLAN.md section 1.3)

- CH340 adapter on PMOD JA: JA2 (FPGA TXD) → adapter RXD, JA3 (FPGA RXD) ← adapter TXD, GND. **Set the adapter to 3.3 V I/O** and leave its VCC unconnected.
- Block select: SW1:SW0 = 00 TX, 01 RX, 10 PLL, 11 CDR. Register 00h returns T / R / P / C.
- 921600 Bd 8N1. `W addr data` (no reply), `R addr` → data, RX `D off n` → n 32-bit words.

# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## What this is

Synthesizable Verilog-2005 RTL for the digital, PHY-side half of a USB 2.0 ULPI transceiver (HS/FS/LS), modelled on the Microchip USB3320 (VID/PID defaults 0424h/0007h). Target process: X-FAB xh018 (D_CELLS_JIHD standard cells, BBSUD8F pads). The analog front end is designed separately; this repo only holds behavioural / Verilog-A models of it.

## Commands

```sh
./run_tests.sh                    # all tb_*.v with Icarus Verilog, in parallel (JOBS=n)
./run_tests.sh ulpi_core rx_      # only testbenches whose name contains one of the words
./run_synth.sh                    # Yosys smoke synthesis of all top levels
./run_synth.sh usb_ulpi_phy_top   # one top level
CORNER=slow ./run_synth.sh        # Liberty corner typ (default) / slow / fast
./run_sta.sh [top ...]            # OpenSTA with constraints/usb_phy.sdc, CORNER=slow (default) / typ / fast
./run_genus.sh [top ...]          # Cadence Genus (syn/genus_synth.tcl), CORNER=slow (default) / typ / fast; SKIPPED without genus
make test | synth | sta | all | clean   # same, with TB= TOPS= CORNER= STA_CORNER= JOBS=
AFE/ams/run_ams_tests.sh [link|pwr]   # Spectre AMS (xrun -ams); no simulator here, only the static netlist check runs
```

- **The build command of each testbench lives in its header comment** (`// iverilog ...` line with `\` continuations). `run_tests.sh` extracts and runs exactly that command. When a testbench needs a new source file, add it to that header line — there is no other file list.
- To run one testbench by hand, copy its header command (e.g. `iverilog -g2005 -o sim_bs usb_bit_stuffer.v tb_usb_bit_stuffer.v && vvp sim_bs`).
- Pass/fail is the **last `TEST PASSED` / `TEST FAILED: ...` line** in the output, not the exit code. New testbenches must self-check and print this line.
- `tb_usb_ulpi_phy_pads` needs `-DDISPLAY_PD_PU_EN` for the pull checks; testbenches/tops that reference `X-FAB/` are skipped when that directory is absent.
- `run_synth.sh` reads every `usb_*.v` and fails on inferred latches or any `check -assert` problem (undriven, multiply driven, loops). With `X-FAB/xh018_lib` present it also maps to D_CELLS_JIHD and requires no generic cells left. New top levels must be added to the `TOPS` list in `run_synth.sh` (and of `run_sta.sh`).
- `run_sta.sh` maps each top for delay (X1 flops; gates with ABC buffering + sizing, `SIZE=0` for the plain unsized X1 mapping), runs OpenSTA with `constraints/usb_phy.sdc` and prints WNS/TNS/#violations and the register count per clock; reports in `build/sta/`. Ideal clocks, no parasitics, placeholder pad / CDR delays in the SDC: estimates, not sign-off. Timing violations do not fail the script.
- `run_genus.sh` / `syn/genus_synth.tcl` read the explicit RTL list of `DOC/genus_file_list.txt` (kept in the Tcl as `RTL_FILES`; a new `usb_*.v` must be added to both). The Tcl flattens with separator `.` and defines Genus versions of the SDC query procs (`usb_port_is_input`, `usb_net_driver`, `usb_driver_cells`, `usb_reset_pins`) before `read_sdc`; the SDC only defines its OpenSTA versions when they are missing, so tool-specific queries go into those procs. Not run in this environment (no Genus).
- Outputs go to `build/`.

## File naming (all in repo root)

- `usb_*.v` — synthesizable RTL. Only these are read by synthesis.
- `tb_usb_*.v` — RTL testbenches; `tb_afe_*.v` — tests of the AFE models; `tb_ams_*_shadow.v` — Icarus shadows of the Spectre AMS testbenches in `AFE/ams/` (same `ams_phy_end.v` and `.vh` sequences, `afe_*_bm.v` models instead of Verilog-A). A failure only in AMS points at the Verilog-A models / connect rules, not the RTL.
- `constraints/usb_phy.sdc` — timing constraints (skeleton; every clock is created only if its port/net exists, so it works on any top).
- `afe_*_bm.v` — testbench-only, real-valued AFE behavioural models (line, terminations, HS TX/RX, squelch, CDR, FS/LS, PLL). Not synthesizable; must never be named `usb_*`.
- `ref_*.v` — testbench-only reference models: the single-clock bit-serial blocks the `clk60` design replaced (`ref_tx_serializer`, `ref_afe_tx_if`, `ref_rx_decoder` with `ref_rx_nrzi_decoder` / `_sync_detect` / `_bit_unstuffer` / `_deserializer` / `_eop_check`, `ref_rx_fsls_frontend`; Plan_60MHz.md P9). Not read by synthesis; their own tests are `tb_ref_*.v`.
- `tx_vec2ser_bm.v` — testbench-only helper: turns the `clk60` TX line vectors back into serial `txd/tx_en/tx_se0` (+ `tx_done`/`tx_underrun` pulses) with the old bit-serial timing, so line checkers keep their cycle numbers. Not the hardware PISO.
- `AFE/ams/ams_ulpi_phy.v` — complete PHY (ULPI pins ↔ AFE pins) for system testbenches: `usb_phy_ulpi_digital` plus pad delays, a 24 MHz REF_DIG, supplies good and VBUS present (core released ~57 µs after `por_n`, so the device models attach at 100 µs); used by `tb_ams_mouse` / `tb_ams_mouse_shadow` (LS HID mouse enumeration over ULPI) `tb_ams_msc` / `tb_ams_msc_shadow` (FS mass-storage device) and `tb_ams_uac` / `tb_ams_uac_shadow` (FS USB audio interface).
- `Tests/USB mass-storage device/` — Verilog-A FS mass-storage device (`usb_fs_msc.va`) and its Icarus port `fs_msc_bm.v` (keep in sync), used by `tb_ams_msc` / `tb_ams_msc_shadow` (FS enumeration + Bulk-Only Transport over ULPI); `README_msc_test.md`, draw.io block diagram, ADE XL file list `ams_msc_file_list.txt`.
- `Tests/USB Audio/` — FS USB Audio Class 1.0 interface (2 in / 2 out, 16 bit, 48 kHz): Verilog-A `usb_fs_uac.va` and Icarus port `fs_uac_bm.v`, both **generated** by `gen_uac_models.py` from one protocol engine (edit the generator, not the models); used by `tb_ams_uac` / `tb_ams_uac_shadow` (FS enumeration, UAC1 requests, isochronous IN / OUT with loopback); `README_uac_test.md`, draw.io diagram, `ams_uac_file_list.txt`. `old/` is the original draft (own PHY model, never compiled), kept for reference.
- `Tests/USB ULPI Mouse/` — the ULPI Link BFM template (`ulpi_tb_template.v`; retries a TX CMD the PHY aborts with `dir`, as ULPI requires), the Verilog-A LS mouse (`usb_ls_mouse.v`, CP1251 comments; not RTL despite the name, outside the root so synthesis never reads it) and its Icarus port `ls_mouse_bm.v` (keep in sync).
- `AFE/veriloga/` Verilog-A models with the same pins/defaults as the `_bm` models; `AFE/spice/` transistor-level references; `AFE/ams/` AMS testbenches.
- Each module's header comment is its detailed spec (pipeline position, timing, corner cases). Read it before changing a module and keep it in sync.

## Architecture

Hierarchy (WORK_PLAN 8.1): chip top `usb_phy_ulpi_chip` = `usb_ulpi_pad_ring` (BBSUD8F pads, protection pulls, NAND tree) + `usb_phy_ulpi_digital` (the whole digital half without pads: RESETB / power-sequencer reset sync, `usb_clk_gen`, `usb_pwr_seq`, `usb_pll_lock_det`, `usb_ulpi_phy_top`, `usb_afe_tx_if8` + `usb_tx_piso`, `usb_afe_rx_if`, `usb_rx_datapath`, `usb_rx_status_sync`, `usb_line_state`; AFE pins as in `DOC/afe_interface_spec.md`). `usb_ulpi_phy_top` (reg file `usb_ulpi_reg_file` + `usb_afe_trim_regs` vendor 30h–3Fh, `usb_mode_term_ctrl`) → `usb_ulpi_phy_if` → `usb_ulpi_core` (input capture/TXCMD decode, `usb_tx_datapath`, reg access FSM, burst mux, bus owner) + `usb_ulpi_rx_path` (RX FIFO, RXCMD gen, out arbiter). Test tops: `usb_ulpi_phy_pads` (pad ring + `usb_ulpi_phy_top`, status inputs as ports, for `tb_usb_ulpi_phy_pads`) and the older reduced `usb_ulpi_tx_top`. `AFE/ams/ams_ulpi_phy.v` wraps `usb_phy_ulpi_digital` for the system tests. The README has the full tree.

- **TX (P6, all on `clk60` up to the PISO):** `usb_tx_holding` (4-byte FIFO, NXT pacing) → `usb_tx_sync_mux` → `usb_tx_path` = `usb_bit_stuffer` → `usb_nrzi_encoder` → `usb_tx_serializer8` (8 line bits per tick, +EOP) → `txd_v/tx_en_v/tx_se0_v` → `usb_afe_tx_if8` (driver select, lead/lag window, pin vectors) → `usb_tx_piso` (`clk_bit`, 8:1 shift loaded on `ld`, idle clamp, AFE pins). Pins come LAT = 9 `clk_bit` cycles later than in the old single-clock chain. The bit-serial `ref_tx_serializer` and `ref_afe_tx_if` are only the reference models of `tb_ref_tx_serializer` / `tb_usb_tx_vec`.
- **RX:** `usb_afe_rx_if` → `usb_rx_datapath`. HS (P5): `usb_rx_hs_sipo` on the CDR clock `clk_rx` (`usb_rx_hs_frontend` unchanged, 1:8 SIPO, word clock `clk_rxw` = `clk_rx`/8) → word FIFO (`usb_rx_elastic_buffer`, `clk_rxw` → `clk60`). FS/LS (P4): `usb_rx_fsls_sampler` (2-FF + 1:8 SIPO on `clk_bit`, word on `ld`; 40×/320× oversampling) → `usb_rx_fsls_dpll` (`clk60`, ≤ 1 bit per tick). Both → one `usb_rx_decoder8` (NRZI decode, SYNC detect, unstuff, deserialize, EOP/error check for ≤ 8 bits per tick, 3 stages, ≤ 4 events per tick) → 8-entry event FIFO → output stage on `clk60`. The serial `ref_rx_decoder` chain is only the reference model of `tb_usb_rx_decoder8`. The datapath exports the newest D+/D−/rxrcv samples (`ls_*`) for `usb_line_state` (`clk60`); `usb_rx_status_sync` only handles squelch, disconnect and VBUS/ID. `ref_rx_fsls_frontend` is kept only as the reference model of `tb_usb_rx_fsls_frontend`.
- **Not implemented:** OpMode 11, soft_reset (exported, not acted on), SuspendM/low-power (the sequencer's `susp_req` / `clk_susp` / `wake` are tied 0), LS-via-FS-preamble, OTG/VBUS control (`otg_ctrl` exported raw). `usb_phy_ulpi_digital` ORs `dir_hold_c` into DIR, so DIR is high while the sequencer holds the core in reset.

### Conventions

- **Clocks (three clocks + two generated, `Plan_60MHz.md` P1–P9):** `clk_bit` = 480 MHz PLL clock, only for small islands (`usb_clk_gen`, `usb_tx_piso`, the FS/LS sampler, the squelch / disconnect / `tx_en` captures, the lock detector's 8-sample word, `clk_en_b` in `usb_pwr_seq`, `bit_rst_n` in `usb_phy_ulpi_digital` / the pads). `clk60` = core clock, generated by `usb_clk_gen` (÷8 Johnson counter, rises at E0) together with the island strobe `ld` (phase 3, edge E4); everything else runs on it. `clk_rx` = CDR clock for `usb_afe_rx_if`'s squelch / lock / delay and `usb_rx_hs_sipo`, whose word clock `clk_rxw` = `clk_rx` / 8 writes the HS word FIFO (same E0/E4 boundary rule). `ref_clk` (24 MHz) only clocks the lock detector's window flag and the power sequencer. There is no `ce60` any more (removed from `usb_clk_gen` in P9). Leaves keep a tick enable `ce` only where their testbench exercises gaps / random ticks (`usb_bit_stuffer`, `usb_tx_holding`, `usb_tx_sync_mux`, `usb_ulpi_bus_owner`, `usb_ulpi_input_capture`, `usb_ulpi_reg_file`); the design ties it to 1. Testbenches that still need the old tick use their own `ce_cnt`, or decode `phase_j == 4'b0111` of `usb_clk_gen`.
- **60↔480 boundary rule:** a `clk_bit` register read by `clk60` logic changes only on `ld`, and one that samples `clk60` data samples only on `ld` (edge E4). Never cross on E0: in simulation `clk60` rises one delta after `clk_bit`, so an E0 crossing is silently zero-cycle (see `usb_clk_gen` header, `tb_usb_clk_gen`). The SDC multicycles (4/3) assume this rule.
- **TB clocks for `clk60` DUTs:** generate `clk60` with a blocking assignment in an `always @(posedge clk_bit)` from a TB tick counter (`ce_cnt == 7` → 1, `ce_cnt == 3` → 0) and `ld = (ce_cnt == 3)`; then TB processes driving on the `ce_cnt == 7` ticks of `clk_bit` behave like zero-skew `clk60` processes (see `tb_usb_ulpi_core`). Don't derive the TB's `clk60` with `<=`.
- CLKOUT: `usb_clk_gen` parameter `CKO_LEAD` (rising-edge flop, default 2 `clk_bit` cycles before E0) and `set CKO_LEAD` in `constraints/usb_phy.sdc` must match; the ULPI I/O constraints derive the CLK pin position from it.
- Reset: active-low asynchronous `rst_n`. The `clk_rx` islands (`usb_rx_hs_sipo`, `usb_afe_rx_if`) release from two synchronizer copies: `rst_rx_n` (single-cycle recovery) only for flops whose D can differ from their reset value at the first edge after release, `rst_rx_m_n` / `rst_rx_m2_n` (2-cycle recovery in the SDC) for the rest; pure data flops have no reset. A new flop there must go into the right group, and `tb_usb_rx_hs_reset` checks it. Equal flop copies (reset copies, fan-out replicas) need `(* keep *)` on separate `always` blocks, or Yosys merges them.
- Speed = ULPI XcvrSelect: `00` HS, `01` FS, `10` LS, `11` sent at FS rate.
- Line encoding: J = 1 / K = 0, LSB first.
- Testbenches typically check against an independent reference/shadow model (e.g. register shadow, packet rebuilt from `txd` by de-NRZI/de-stuff) and vary `ce` patterns and backpressure.

## Planning documents

Progress is tracked by phase IDs in these docs; update their status tables when finishing work:
- `WORK_PLAN.md` — digital section (phases 0–9, discrepancies D*, risks R*).
- `AFE_INTEGRATION_PLAN.md` — AFE boundary (phases A0–A8, items I*); `DOC/afe_interface_spec.md` — draft AFE↔digital pin spec (Fixed/Proposed/TBC).
- `Plan_60MHz.md` — clock-domain migration plan.
- `DOC/` holds the ULPI 1.1 spec and USB3300/USB3320 datasheets (PDF).

## Confidential PDK data

`X-FAB/` (BBSUD8F.v, VLG_PRIMITIVES.v, IO_CELLS_JIF3V.v, xh018 Liberty/LEF/Verilog) is confidential X-FAB PDK data and must never be committed or published. `.gitignore` excludes it along with `build/`, `*.vcd` and `sim_*`; never force-add anything under `X-FAB/`.

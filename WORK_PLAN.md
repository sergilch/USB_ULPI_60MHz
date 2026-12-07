# Work Plan — Fully Functional Digital Section of the USB 2.0 ULPI PHY

*Based on `usb_phy_ulpi_digital_description.md`, the detailed diagrams in `DOC/Diagramm/` (`usb_phy_ulpi_digital`, `ulpi_interface_controller`, `ulpi_register_file`, `afe_interface`) and the RTL in the repository root as of 2026-11-08. Updated 2026-11-10 for the pad wrapper, the register-access fixes and Phase 1A (ULPI interface follow-ups). The integration with the analog front end (HS RX, HS TX, CDR + PLL) and the analog blocks still missing are planned separately in `AFE_INTEGRATION_PLAN.md`.*

---

## 1. Goal and scope

**Goal:** a synthesizable Verilog-2005 digital core that, together with the AFE (developed separately), works as a complete ULPI 1.1 USB 2.0 PHY for HS, FS and LS, modelled on the USB3320. It covers everything inside the blue "DIGITAL CORE" box of the block diagram, plus the digital side of the AFE interface.

**In scope:** ULPI interface controller, TX path, RX path, register file, mode/termination control, HS support logic, OTG/VBUS control, line-state/event detection, clock/reset/power management, the AFE interface (digital part) and DFT hooks.

**Out of scope:** the analog blocks (transmitter, receiver, PLL/CDR, terminations, comparators, regulator), the physical level-shifter and isolation cells (only their control signals are in scope), and the pad cells themselves. Their interface to the digital core, the open questions for the analog team and the missing analog blocks are in `AFE_INTEGRATION_PLAN.md` (phases A0–A9). The pad *wrapper* (`usb_ulpi_phy_pads`, X-FAB `BBSUD8F` cells) is in scope.

---

## 2. Current state (gap analysis)

### 2.1 Already implemented

These blocks exist in RTL. All 22 RTL testbenches (plus 4 for the AFE behavioural models, 2026-11-10) pass with Icarus Verilog.

| Diagram block | RTL module(s) | Status |
|---|---|---|
| ULPI Interface Controller: input capture, TXCMD decoder | `usb_ulpi_input_capture` | Done, unit-tested |
| ULPI Interface Controller: bus-owner FSM, output registers | `usb_ulpi_bus_owner` | Done, unit-tested. 2026-11-10: `rd_turn` (DIR right after the read NXT) |
| ULPI holding state (STP unexpectedly high) | `usb_ulpi_core` | Done 2026-11-10 (Phase 1A.3); covered by `tb_usb_ulpi_phy_pads` |
| ULPI Interface Controller: register access FSM | `usb_ulpi_reg_access` | Done; covered by the integration TBs. 2026-11-10: `rd_pend`; fixed-latency read (`rd_turn`, ULPI Fig. 22 / 30), Phase 1A.1 |
| ULPI Interface Controller: RX data handler, RXCMD generator, output arbiter | `usb_ulpi_rx_handler`, `usb_ulpi_rxcmd_gen`, `usb_ulpi_out_arbiter`, `usb_ulpi_rx_path` | Done; covered by `tb_usb_ulpi_phy_if` |
| Register read data merge | `usb_ulpi_burst_mux` | Done. 2026-11-10 fix: no PHY burst starts while `rd_pend` = 1. Before, a pending RXCMD went out in the read-data cycle, ahead of the register byte. Found by `tb_usb_ulpi_phy_pads` |
| TX Holding Reg / Ctrl | `usb_tx_holding` | Done, unit-tested |
| Bit Stuffer | `usb_bit_stuffer` | Done, unit-tested |
| Serializer 8:1 + EOP Gen | `usb_tx_serializer8` (clk60, 8 bits per tick, Plan_60MHz.md P6); `usb_tx_serializer` = bit-serial reference model | Done, unit-tested (`tb_usb_tx_vec`: bit-exact against the reference) |
| ULPI Register File (immediate map 00h–18h, mirrored at extended 00h–3Fh) | `usb_ulpi_reg_file` | Done, unit-tested. 2026-11-10 fix: extended 00h–3Fh now reach the immediate registers (ULPI 1.1 §4); before, they read 00h and ignored writes. Reads are answered in the same tick (needed for the fixed read timing). It is the only register file in the design (`u_core.u_rf`) |
| SYNC + PID/Data Mux | `usb_tx_sync_mux` | Done, unit-tested (added 2026-11-08) |
| NRZI Encoder | `usb_nrzi_encoder` | Done, unit-tested (added 2026-11-08) |
| TX path wrapper (stuffer → NRZI → serializer, underrun discard) | `usb_tx_path` | Done, unit-tested (added 2026-11-08) |
| RX front ends (HS capture on the recovered clock, FS/LS DPLL) | `usb_rx_hs_frontend`, `usb_rx_fsls_frontend` | Done, unit-tested (added 2026-11-08). FS/LS replaced 2026-11-14 by `usb_rx_fsls_sampler` + `usb_rx_fsls_dpll` (60 MHz migration, `Plan_60MHz.md` P4); HS front end since 2026-11-15 inside `usb_rx_hs_sipo` (P5) |
| NRZI Decoder, SYNC Detect, Bit Unstuffer, Deserializer 1:8, EOP + RxError Check | `usb_rx_nrzi_decoder`, `usb_rx_sync_detect`, `usb_rx_bit_unstuffer`, `usb_rx_deserializer`, `usb_rx_eop_check`, wrapper `usb_rx_decoder` | Done, unit-tested (added 2026-11-08) Since 2026-11-15 (`Plan_60MHz.md` P5) the design uses `usb_rx_decoder8` for all speeds; the serial chain is its reference model. |
| Elastic Buffer (CDC) | `usb_rx_elastic_buffer` | Done, unit-tested (added 2026-11-08). Since P5 the HS word FIFO (`clk_rxw` → `clk60`, 16-bit words) |
| RX datapath wrapper | `usb_rx_datapath` | Done; `tb_usb_rx_datapath` (TX → RX loopback) passes |
| Interconnect | `usb_tx_datapath`, `usb_ulpi_core`, `usb_ulpi_phy_if`, `usb_ulpi_phy_top` | Done; `tb_usb_ulpi_tx_top`, `tb_usb_ulpi_core`, `tb_usb_ulpi_phy_if` pass |
| Pad wrapper (BBSUD8F for CLK, DATA, DIR, NXT, STP, RESETB; protection pulls; RESETB synchronizer; NAND tree) | `usb_ulpi_phy_pads` | Done; `tb_usb_ulpi_phy_pads` (register access at the pins) passes (added 2026-11-10) |

### 2.2 Missing or incomplete

| Diagram block | What is missing |
|---|---|
| RX datapath integration | `usb_rx_datapath` (done, see 2.1) is not instantiated in `usb_ulpi_phy_top`, which still takes `rx_*` as ports; 2026-12-07 (8.1): wired in the full top `usb_phy_ulpi_digital`. |
| Line State / Event Detector | 2026-11-11: `usb_rx_status_sync` and `usb_line_state` exist (3.1 / 3.2, AFE plan A5), standalone; `linestate` and `host_disc` are still inputs of `usb_ulpi_phy_top`; driven by them in the full top `usb_phy_ulpi_digital` since 2026-12-07 (8.1). Low-power LineState and wake-up events (5.6) are open. |
| Mode / Termination Control | 2026-11-11: `usb_mode_term_ctrl` inside `usb_ulpi_phy_top` (3.3 / 3.4): termination enables (USB3320 Table 5-1, break before make), OpMode 10 framing, `drv_dis` for OpMode 01. The enables and `drv_dis` reach the AFE pins in `usb_phy_ulpi_digital` (8.1, 2026-12-07). OpMode `11` transmits like `00` (not supported). |
| HS Handshake / Chirp support | 2026-11-11 (3.5, decision D3): the PHY-side support is done: chirp TX in OpMode 10 (no SYNC / stuffing / NRZI / EOP, no J in the `TX_EN` lead), chirp LineState, terminations. The handshake runs in the Link, as ULPI intends. Verified with Link models through the AFE models in `tb_usb_afe_chirp`; at the ULPI pins it waits for the system TB (8.2). |
| OTG / VBUS Control | Not implemented. `otg_ctrl` is exported raw; VBUS/ID status are top-level inputs with no filtering. |
| Clock / Reset / Power Mgmt | Not implemented. `ce60` and `rst_n` are top-level inputs; `soft_reset`, `suspendm` and `dir_hold` have no logic. |
| ULPI low-power mode | Not implemented: SuspendM entry, LineState on DATA[1:0] while DIR is held, wake-up via STP or a bus event, ClockSuspendM, AutoResume. |
| AFE Interface (digital) | 2026-11-11: TX retiming (`usb_afe_tx_if`), RX capture (`usb_afe_rx_if`), status sync (`usb_rx_status_sync`), termination ordering (`usb_mode_term_ctrl`), PLL lock / CLKOUT (`usb_pll_lock_det`, `usb_clk_gen`), power sequencer (`usb_pwr_seq`) and trim registers (`usb_afe_trim_regs`) exist; all wired in `usb_phy_ulpi_digital` (8.1, 2026-12-07). |
| DFT / Test Modes | Not implemented: loopback, analog test mux control, scan and BIST hooks. |
| Register file extras | Extended 40h–FFh read 00h; Carkit (19h–1Fh) is not implemented; vendor 30h–3Fh = `usb_afe_trim_regs` (2026-11-11); Interface Control bits are stored but have no effect. |
| Top level | There is no `usb_phy_ulpi_digital` top level that ties the PHY core to the AFE interface. `usb_ulpi_phy_pads` currently wraps `usb_ulpi_phy_top` only. |
| Pad wrapper | The pull pin polarity of BBSUD8F (pull-up at PUEN = 0, pull-down at PUEN = 1 / PDEN = 0) comes from the simulation model only, not checked against the X-FAB datasheet (D8). DIR / NXT / CLK stay driven while RESETB is low; the USB3320 tri-states them (D9). The output cells are not switched to input mode for the NAND-tree test. The X-FAB files (`BBSUD8F.v`, `VLG_PRIMITIVES.v`, `IO_CELLS_JIF3V.v`) are not in the public repo, so `tb_usb_ulpi_phy_pads` only runs where a local PDK copy exists. |

---

## 3. Discrepancies to resolve first

Some points in the description don't match the RTL or the ULPI/UTMI+ model. They need a decision before the matching work packages start.

| # | Topic | Description says | RTL / standard | Recommendation |
|---|---|---|---|---|
| D1 | **Clocking** | Two clock domains: `clk60` and `clk_bit` "recovered by the CDR". | *Until 2026-11-14:* all RTL on one clock, the PLL `clk_bit` (480 MHz), with `ce60` as the 60 MHz enable. *Since `Plan_60MHz.md` P1–P8 (2026-11-15):* core on `clk60` (generated from `clk_bit` ÷ 8 by `usb_clk_gen`), small `clk_bit` islands, `clk_rx` + its word clock `clk_rxw` for the HS front end / SIPO up to the word FIFO (D10). | Keep the single PLL clock for the core and the TX path. Treat the CDR-recovered clock as a third, RX-only domain that ends at the elastic buffer, whose read side is `clk_bit` + `ce60`. 2026-11-10: the AFE description confirms a recovered clock from a PLL-assisted CDR that free-runs near 480 MHz without data (matches the RTL); a retimed data output and the lock time are still open (`AFE_INTEGRATION_PLAN.md` I1, I2). 2026-11-15: superseded for the core by D10 (`clk60`); the CDR clock is still the third domain, now ending at the HS word FIFO (`clk_rxw` → `clk60`) instead of the elastic buffer read side on `clk_bit` + `ce60`. |
| D2 | **FS/LS receive** | The CDR recovers `clk_bit` at 480 / 12 / 1.5 Mbps. | FS/LS usually doesn't use the HS CDR. | Recover FS/LS data digitally: oversample `rxrcv` / `rxdp` / `rxdm` on `clk_bit` (40× for FS, 320× for LS) with a small DPLL. This needs no analog support and reuses the `FS_DIV` / `LS_DIV` parameters. |
| D3 | **HS chirp FSM** | The PHY has an "HS Handshake / Chirp FSM" (chirp-K, KJ detection, reset, suspend/resume). | In ULPI/UTMI+ the **Link** runs the HS handshake. It uses OpMode `10` + TXCMD NOPID with 00h data to send chirps and watches LineState in RXCMDs. | Implement the PHY-side support, not an autonomous FSM: chirp transmission without SYNC/EOP/stuffing/NRZI, correct LineState in chirp and HS modes, and HS disconnect sampling. An autonomous FSM is only needed if the Link is a custom controller that expects it. |
| D4 | **OpMode 10 framing** | NRZI is "bypassed in chirp and test modes". | The RTL bypasses stuffing and NRZI but still sends SYNC and EOP (`sync_dis` = 0, no EOP-suppress input on the serializer). | Check ULPI 1.1 / UTMI+ for what is sent in OpMode `10`, then drive `sync_dis` and an EOP-suppress control from Mode Control. ✅ Resolved 2026-11-11 (ULPI 1.1 3.8.2.3, 3.8.5.3 / 3.8.5.4, 3.8.5.6): OpMode 10 sends no SYNC (the Link uses TXCMD NOPID), no stuffing, no NRZI, and no EOP, except that a host at FS / LS appends the FS / LS EOP to its resume K. `usb_mode_term_ctrl` drives `sync_dis` / `eop_dis`. OpMode 11 (optional) is not supported. |
| D5 | **Carkit / serial modes** | The register map lists the Interface Control bits FsLsSerialMode 6-pin / 3-pin, CarkitMode and Indicator*. | Stored, no effect. | Declare them out of scope for the first release: readable and writable, no effect, documented. Add them later if a target Link needs serial mode. |
| D6 | **"idle 00h" output** | The arbiter priority list ends with "4) idle 00h". | `usb_ulpi_out_arbiter` ends the burst instead (DIR falls); ULPI has no idle byte while DIR = 1. | Keep the RTL behaviour and update the diagram text. |
| D7 | **Register read timing** | ULPI 1.1 Figures 22 / 30: DIR rises in the cycle after the NXT that consumes the last byte of the read, and the data follows in the next cycle. | Was: DIR in N+4, data in N+5 (the register file answered one tick after a request that started only after the acknowledge). | ✅ Resolved 2026-11-10 (1A.1): turnaround in N+1, data in N+2, DIR low in N+3. The register file answers in the same tick, and the bus owner takes the bus on `rd_turn` although NXT is high. The strict Link models check this. |
| D8 | **BBSUD8F pull control** | — | The model pulls up at PUEN = 0 and pulls down at PUEN = 1, PDEN = 0. That polarity is unusual for a pin named "enable". | Open: confirm it in the X-FAB IO_CELLS_JIF3V databook before tape-out (not available in the repo or on the build machine). If the model is wrong, invert `stp_puen` / `data_pden` in `usb_ulpi_phy_pads`. |
| D9 | **ULPI outputs during reset** | ULPI 1.1 §3.12: during power-up or while the clock is not running the PHY asserts DIR. USB3320: while RESETB is low, all ULPI outputs are tri-stated. | `usb_ulpi_phy_pads` drives DIR = 0, NXT = 0 and CLK while RESETB is low. | Decide with the clock / reset work (Phase 5.1 / 5.4): tri-state DIR / NXT / CLK (EN = 1) while RESETB or POR is active (USB3320 behaviour), and hold DIR high from the release of reset until the PLL is locked (ULPI). |
| D10 | **Core clock (Plan_60MHz.md)** | — | 480 MHz single-clock core with `ce60` multicycles; does not close at the slow corner (R1). | Proposed 2026-11-14, open for the analog-team parts (part (a) and (d) implemented in `Plan_60MHz.md` P1–P8, 2026-11-15; (b) implemented as the digital SIPO, the analog answer is still open): (a) move the core to a real 60 MHz clock `clk60` generated by `usb_clk_gen` (÷8 of `clk_bit`), with small 480 MHz islands on `clk_bit` / `clk_rx`; (b) keep the CDR serial and do the 1:8 SIPO digitally, unless the CDR can deliver 1:8 data with a 60 MHz word clock (I12 / Q1 reworded); (c) ULPI I/O timing reference = CLKOUT vs. the `clk60` tree, with the CLKOUT launch selectable in `clk_bit` steps (Plan 3.4, K2). Decided in P1: (d) 60↔480 boundary registers change / sample only on `ld` (E4, half a `clk60` period from the `clk60` edge), multicycle 4 / 3 both ways (Plan 3.4; race-free in simulation, ±3 `clk_bit` skew tolerance). |

---

## 4. Work packages

Each package lists its deliverables, dependencies and "done" criteria. Every new module follows the repository conventions: Verilog-2005, a spec in the header comment, `clk60` (leaves with a `ce` enable tied to 1; 480 MHz only in small `clk_bit` / `clk_rx` islands, `Plan_60MHz.md`), active-low async `rst_n`, and a self-checking testbench `tb_<module>.v` with an `errors` counter, the `TEST PASSED` / `TEST FAILED` line, a watchdog and a VCD dump.

Size: **S** ≈ one small module + testbench, **M** ≈ a few modules or one complex FSM, **L** ≈ a subsystem.

### Phase 0 — Infrastructure (S)

| ID | Task |
|---|---|
| 0.1 | ✅ Done 2026-11-10: `run_tests.sh`, plus a `Makefile` that wraps it (`make test`; `make` is not installed on the build machine yet). Takes the build command from each TB header (the pad TB's includes `-DDISPLAY_PD_PU_EN`), runs in parallel into `build/`, summarises the `TEST PASSED` / `FAILED` lines, skips TBs that need `X-FAB/` when it is missing, and returns a failing exit code. Selection by name: `./run_tests.sh ulpi_core rx_`. |
| 0.2 | Add a lint step: `verilator --lint-only -Wall` on every RTL file (Verilator is installed now). Clean up the warnings that already exist: WIDTHEXPAND in `usb_ulpi_rx_handler` and `usb_ulpi_reg_access`, and UNOPTFLAT on `rdy` in `usb_ulpi_bus_owner`. Leave the vendor pad model out of the lint. |
| 0.3 | ✅ Done 2026-11-10: `run_synth.sh` (`make synth`, Yosys 0.33). Per top level (`usb_ulpi_phy_top`, `usb_ulpi_phy_pads`, `usb_rx_datapath`, `usb_ulpi_tx_top`): `synth -flatten`, fail on latches and on `check -assert`, map onto the xh018 D_CELLS_JIHD library (`CORNER=typ/slow/fast`) with no generic cells left, and report cells, flip-flops and area. BBSUD8F is a black box. All four pass; typ corner: `usb_ulpi_phy_top` ≈ 1,690 cells / 364 flip-flops / ≈ 39,800 µm² (assuming µm² as the Liberty area unit), `usb_rx_datapath` ≈ 1,190 / 436 / ≈ 37,000. Timing analysis is not part of it (9.1 / 9.3). |
| 0.4 | Optional: GitHub Actions workflow that runs 0.1–0.3 on every push. On a public runner there is no PDK: `run_tests.sh` skips the pad TB and `run_synth.sh` runs generic synthesis only, both by design. |

**Done when:** the six existing unit TBs pass via `make test`, and lint and synthesis run without errors. Status: 0.1 and 0.3 done (all 22 TBs via `run_tests.sh`, synthesis clean); 0.2 (lint cleanup) and 0.4 (CI) open.

### Phase 1 — Complete the TX path (M) — ✅ done 2026-11-08 (except 0.x infrastructure)

| ID | Task |
|---|---|
| 1.1 | **`usb_tx_sync_mux`**: SYNC generation per speed (HS: 32-bit SYNC, FS/LS: 8-bit SYNC, both in pre-NRZI data bits), the PID byte `{~PID, PID}`, NOPID pass-through, header-only packets (`hdr_empty`), and `sync_dis`. Ports as instantiated in `usb_tx_datapath.v`. |
| 1.2 | **`usb_nrzi_encoder`**: NRZI (0 = transition, starting from J = 1), passes `nbits` / `last` through, `bypass_en` pass-through, reset to J at each packet. |
| 1.3 | **`usb_tx_path`**: `usb_bit_stuffer` → `usb_nrzi_encoder` → `usb_tx_serializer`, ports as in `usb_tx_datapath.v`. `bypass_en` drives `stuff_dis` and the NRZI bypass. |
| 1.4 | Unit TBs for 1.1 and 1.2. |
| 1.5 | Build and pass the existing integration TBs `tb_usb_ulpi_tx_top`, `tb_usb_ulpi_core` and `tb_usb_ulpi_phy_if`. |

**Done when:** all nine existing testbenches pass.

### Phase 1A — ULPI interface follow-ups (S–M) — ✅ 1A.1–1A.3 done 2026-11-10, 1A.4 partly (D8 open)

Raised by `tb_usb_ulpi_phy_pads` (2026-11-10).

Results:
- **1A.1:** the read timing at the pins was NXT in N, DIR in N+4, data in N+5; it is now turnaround in N+1, data in N+2, DIR low in N+3, for immediate and extended reads. `usb_ulpi_reg_access` reads in the turnaround tick, from the captured command or address byte, and drops its request / wait states. `usb_ulpi_reg_file` answers in the same tick. `usb_ulpi_bus_owner` has the new `rd_turn` input.
- **1A.2:** the Link models in `tb_usb_ulpi_core` and `tb_usb_ulpi_phy_pads` take the read data from the pins and check the cycle timing; `tb_usb_ulpi_bus_owner` has a directed `rd_turn` case, and `tb_usb_ulpi_reg_file` checks the same-tick answer. `tb_usb_ulpi_phy_if` has no register reads (its register file inputs are tied off), so nothing changed there. The old RTL fails the strict TBs.
- **1A.3:** holding state in `usb_ulpi_core`: with STP high outside a transfer, no command is decoded or acknowledged and DIR stays low; the pending RXCMD changes go out as one RXCMD when STP falls. Tested in `tb_usb_ulpi_phy_pads` with STP driven high (command-like bytes on DATA), STP held high after a register write, and a tri-stated Link with the pad pull-up; the TB fails if the holding logic is removed.
- **1A.4:** against the USB3320 datasheet: the STP pull-up behaves the same; the DATA pull-downs differ but within ULPI 1.1 (kept, documented in the wrapper); no RESETB pull, as on the USB3320. The BBSUD8F polarity (D8) needs the X-FAB databook. New finding D9 (outputs during reset), moved to Phase 5.

| # | Deliverable |
|---|---|
| 1A.1 | **Fixed-latency register read** (D7): DIR in the cycle after the RegRead acknowledge, data in the next cycle. Keep the `rd_pend` interlock and the existing TX / register interlocks. |
| 1A.2 | **Strict Link models**: in `tb_usb_ulpi_core`, `tb_usb_ulpi_phy_if` and `tb_usb_ulpi_phy_pads`, the read data is the first byte after the turnaround, taken from the pins only. After 1A.1, also check the Figure 22 timing. |
| 1A.3 | **ULPI holding state** (§3.12): STP high while the PHY does not expect it → ignore DATA, keep DIR low, collect RXCMD changes into one RXCMD after leaving. Add a TB case in which the Link tri-states its outputs and the pad pulls hold STP high. |
| 1A.4 | **Pad wrapper review**: confirm the BBSUD8F pull polarity (D8), decide on a RESETB pull, and confirm the DATA pull-down condition (now: protection on and PHY not driving) against the USB3320. |

**Done when:** all TBs pass with the strict Link models, and D7 / D8 are closed. Status: all 22 TBs pass; D7 closed; D8 waits for the X-FAB databook.

### Phase 2 — RX datapath (L) — ✅ done 2026-11-08

Decisions D1 and D2 were taken as recommended, as working assumptions to be confirmed with the analog team: the HS bit chain runs on the CDR's recovered clock `clk_rx` (the CDR is assumed to free-run while there is no signal), and FS/LS data is recovered by a DPLL on `clk_bit`. Only `usb_rx_hs_frontend` depends on D1. Deviation from the diagram: SYNC detection is a separate stage between the NRZI decoder and the unstuffer (`usb_rx_sync_detect`), because the unstuffer must know where SYNC ends. The HS receiver only rearms SYNC detection when it goes inactive (squelch), so packets need an idle gap long enough for the squelch detector. Not done from the list below: babble detection.

The chain from the diagram, with the interface to `usb_ulpi_rx_path` that already exists (`rx_start`, `rx_valid`/`rx_data`, `rx_end`, `rx_error`).

| ID | Task |
|---|---|
| 2.1 | **RX front end / capture**: HS: capture the CDR data on the recovered clock, gated by CDR lock and squelch. FS/LS: oversampling DPLL on `clk_bit` with edge-based bit-centre tracking (decision D2). |
| 2.2 | **SYNC detect + deserializer 1:8**: HS SYNC with a tolerance for bits lost at the start (the squelch/CDR lock eats some leading SYNC bits); FS/LS `KJKJKJKK`; byte alignment; LSB first. |
| 2.3 | **NRZI decoder**. |
| 2.4 | **Bit unstuffer**: removes the 0 after six 1s; a seventh 1 is a stuff error (in HS it also marks the EOP). |
| 2.5 | **EOP detect + RxError check**: HS EOP (bit-stuff violation / squelch), FS/LS EOP (SE0 ≥ 1 bit, then J), a non-integral byte count at EOP, a missing EOP and babble timeout → `rx_error`. |
| 2.6 | **Elastic buffer (CDC)**: recovered-clock write side, `clk_bit` + `ce60` read side, Gray-coded pointers, sized for the worst-case ±500 ppm drift over a maximum-length packet, plus overflow/underflow → `rx_error`. For FS/LS (already on `clk_bit`) it reduces to a bypass or a simple FIFO. |
| 2.7 | **`usb_rx_datapath`** wrapper that connects 2.1–2.6 to `usb_ulpi_rx_path`, with RX disabled while the PHY transmits. |
| 2.8 | Unit TBs for each block, plus a **TX → RX digital loopback** test: random packets through `usb_tx_path` → line model (jitter, ppm offset, lost leading SYNC bits) → RX datapath, and compare the bytes. |

**Done when:** loopback passes for HS/FS/LS over random lengths and data, including the 6-ones corner cases and injected stuff/EOP errors.

### Phase 3 — Line state, mode and termination control (M)

| ID | Task |
|---|---|
| 3.1 | **Receiver status sync + glitch filter** (AFE interface): 2-FF sync of `rxdp`, `rxdm`, `rxrcv`; sync + N-cycle programmable filter for `squelch` and `disc`. ✅ 2026-11-11: `usb_rx_status_sync` (+ `usb_rx_status_flt`), also with the VBUS / ID sync + debounce of 4.1; filter lengths are ports until 6.4; `tb_usb_rx_status_sync`. 2026-11-15 (Plan_60MHz.md P7): outputs on `clk60`, squelch / disconnect filters in ticks (a 7-flop `clk_bit` island takes squelch on `ld` and ORs disc per tick), VBUS / ID synchronized on `clk60`. |
| 3.2 | **Line State / Event Detector**: FS/LS LineState = `{DM, DP}` (SE0 / J / K / SE1); in HS mode LineState comes from squelch (`!squelch` → J, squelch → SE0); chirp-mode qualification; HostDisconnect from `disc` (sampled during the HS EOP in host mode). Replaces the `linestate` / `host_disc` top-level inputs. ✅ 2026-11-11: `usb_line_state` (SE0 / SE1 filter 2 / 14 ticks, HS squelch, chirp = squelch + differential receiver, HostDisconnect ORed over the HS TX window in host mode); `tb_usb_line_state`, and FS / LS through the AFE models in `tb_usb_afe_fsls`. Wiring in place of the top-level inputs: 8.1. |
| 3.3 | **Mode / Termination Control**: decode XcvrSelect / TermSelect / OpMode / OTG pull-down bits into `dp_pullup_en`, `hs_term_en`, `dp_pulldown_en`, `dm_pulldown_en`, using the UTMI+/ULPI termination table (device and host roles). OpMode `01` = driver disabled; `11` handled per ULPI 1.1 (check what the spec defines for it). Switches on a `ce60` edge, in a fixed order (HS termination off before pull-up on), all off in reset/isolation. ✅ 2026-11-11: `usb_mode_term_ctrl` (also `dm_pullup_en` for an LS peripheral, an optional pin); `BBM_TK` = 2 ticks; `tb_usb_mode_term_ctrl` checks every Table 5-1 row and all 128 combinations. |
| 3.4 | **TX control from Mode Control**: `sync_dis` and EOP suppression for OpMode `10` (decision D4), TX disabled for OpMode `01`, and HS vs. FS/LS driver mode on `tx_speed`. ✅ 2026-11-11: `tx_bypass` / `tx_sync_dis` / `tx_eop_dis` / `drv_dis` from `usb_mode_term_ctrl`; new `eop_dis` input of the serializer (through `usb_tx_path`, `usb_tx_datapath`, `usb_ulpi_core`, `usb_ulpi_phy_if`); `usb_afe_tx_if` `lead_first`. |
| 3.5 | **HS support (decision D3)**: chirp-K / chirp-J transmission through OpMode `10` with 00h data, LineState behaviour during chirp, and resume / remote-wakeup K signalling through the same path. ✅ 2026-11-11 (PHY side, D3): chirp K / J and FS / LS resume K through OpMode 10, chirp LineState in `usb_line_state`. Open: ULPI says the PHY holds NXT high for chirp / resume NOPID data until STP; `usb_tx_holding` still paces NXT by the bit rate, which matters only at FS / LS (resume K, 8 bit times per byte). |
| 3.6 | Unit TBs, plus integration scenarios: device attach (pull-up on), HS handshake driven by a Link model (chirp K, host KJ chirps → switch to HS termination), suspend/resume K, reset SE0. ✅ 2026-11-11 below the ULPI interface: `tb_usb_afe_chirp` (attach, reset, HS handshake, HS traffic, disconnect, suspend, remote wake-up, resume) with two PHY ends and the AFE models. The same sequence at the ULPI pins belongs to the system TB (8.2). |

**Done when:** a Link model can run a complete device attach → HS handshake → HS traffic sequence against the core with an AFE line model.

### Phase 4 — OTG / VBUS control (S)

| ID | Task |
|---|---|
| 4.1 | **VBUS / ID interface**: 2-FF sync + filter (optional ms-range debounce) for `a_vbus_vld`, `sess_vld`, `sess_end`, `id_gnd` (✅ 2026-11-11 in `usb_rx_status_sync`: debounce of `vb_flt` + 1 `ce60` ticks, up to 1.09 ms); registered control outputs `id_pullup`, `drvvbus`, `chrg_vbus`, `dischrg_vbus` from OTG Control. |
| 4.2 | ID sampling with `IdPullup` (only sample ID while the pull-up is on, with a settling delay); `DrvVbusExternal` / `UseExternalVbusIndicator` handling, or document them as not supported. |
| 4.3 | Move the VbusState mapping out of `usb_ulpi_phy_top` into this block. |
| 4.4 | Unit TB: RXCMD and interrupt-latch behaviour on VBUS/ID changes, through the existing IE masks. |

### Phase 5 — Clock, reset, power and low-power mode (L)

| ID | Task |
|---|---|
| 5.1 | **Reset synchronizers**: `RESETB` / POR → `rst_n` per domain (`clk_bit`, recovered clock), async assert / sync release, held until `pll_lock` and `pwr_good`. The synchronizer for the RESETB pin exists in `usb_ulpi_phy_pads` (`core_rst_n`; on `clk60` since 2026-11-14, Plan_60MHz.md P2); POR, `pll_lock`, `pwr_good` and the recovered-clock domain are still open. Since P7 the pads also export `bit_rst_n` (`core_rst_n` re-synchronized on `clk_bit`) for the `clk_bit` islands; the recovered-clock domain has its synchronizer in `usb_rx_hs_sipo` (P5). Includes the pad behaviour during reset (D9). |
| 5.2 | **`ce60` generator**: divide `clk_bit` by 8, phase-aligned with the `clk60` the PLL sends to `CLKOUT`. It is currently a top-level input. ✅ 2026-11-10: `usb_clk_gen` generates `ce60` and `CLKOUT` itself (glitch-free start / stop, `clk_on`); not wired into `usb_ulpi_phy_pads` yet (8.1). 2026-11-14 (Plan_60MHz.md P1): Johnson ÷8 counter, free-running core clock `clk60`, island strobe `ld` and `phase_j`; CLKOUT port renamed `clkout`; `tb_usb_clk_gen`. 2026-11-15 (P8): `ce60` is no longer used by any RTL instance (the core and every block below it run on `clk60`); it stays an output for the standalone leaf testbenches until P9. |
| 5.3 | **PLL / CDR control**: `refsel[1:0]` → divider code (19.2 / 24 / 26 MHz), `pll_en` / `cdr_en` sequencing, lock sync + lock filter, loss-of-lock flag. ✅ 2026-11-10 except the sequencing: `usb_pll_lock_det` (frequency-window lock detector, dead-clock check, sticky `lol`, REFSEL decode; AFE plan A4). `pll_en` / `cdr_en` sequencing goes into the power sequencer (5.4). 2026-11-15 (Plan_60MHz.md P7): detector on `clk60`, count = ticks × 8 + position in a `clk_bit` sample word, exact against a bit-rate counter. |
| 5.4 | **Power sequencer**: `pwr_good` → `bias_en` → `pll_en` → wait for lock → release reset → `iso_en` off; suspend sequence (TX, HS RX and PLL off; FS/LS receiver, squelch and resume detect stay on). ✅ 2026-11-11: `usb_pwr_seq` on `ref_clk` (also lock timeout / retry, relock on loss of lock, CLKOUT stopped low before the PLL, supply loss); `tb_usb_pwr_seq`. Standalone until 8.1. |
| 5.5 | **`soft_reset`** (Function Control Reset bit): reset the core datapath and the ULPI state machines without clearing the register file (check this against ULPI 1.1). |
| 5.6 | **ULPI low-power mode controller**: SuspendM = 0 → finish the current transfer, hold DIR high (`dir_hold`), drive LineState on DATA[1:0] and the interrupt on DATA[3] (check the pin mapping in ULPI 1.1), stop `CLKOUT` if ClockSuspendM = 0, keep the register file contents. Wake-up when the Link asserts STP or on a bus event (resume K, reset SE0, VBUS/ID change), restart the PLL, wait for lock, drop DIR, send an RXCMD. AutoResume handling. |
| 5.7 | TBs: power-up sequence, soft reset in the middle of a packet, suspend → resume (Link-initiated and host-initiated), clock stop/restart. |

### Phase 6 — AFE interface, digital part (M)

The boundary to the existing analog blocks (pin mapping, `TX_EN` lead / lag, digital PLL / CDR lock detection, level shifting) is specified in `AFE_INTEGRATION_PLAN.md`, sections 3 and 5.2; the integration phases A2–A4 there build on 6.1–6.3.

| ID | Task |
|---|---|
| 6.1 | **TX data boundary**: retiming flops for `txd`, `tx_en`, `tx_se0`, driver-mode decode from `tx_speed`, clamped to idle when TX is disabled or isolated. ✅ 2026-11-10: `usb_afe_tx_if` (AFE plan A2; since 2026-11-15 split into `usb_afe_tx_if8` on clk60 + `usb_tx_piso` on clk_bit, Plan_60MHz.md P6), with the `TX_EN` lead / lag and the FS/LS driver controls; `tx_lead` / `tx_lag` / `drv_dis` / `iso_en` are ports until 6.4, 5.4 and the OpMode logic drive them. Not wired into the top level yet (8.1). |
| 6.2 | **RX data capture / clock buffer**: capture flops for `rxd` on the recovered clock, data gated until CDR lock (`rx_valid_lock`). ✅ 2026-11-10: capture and gating in `usb_rx_hs_frontend` (Phase 2); `usb_afe_rx_if` (AFE plan A3) adds `RX_EN` / `CDR_EN`, input isolation, `hs_cdr_lock` from a squelch-release delay (`lock_dly`) and squelch-latency compensation (`sq_comp`). Config inputs are ports until 6.4; not wired into the top level yet (8.1). |
| 6.3 | **Termination / pull outputs**: output registers for the Phase 3 controls, safe reset defaults. |
| 6.4 | **Trim / enable register block**: a config-bus slave reached through the ULPI extended or vendor register map (e.g. 30h–3Fh or the extended map via 2Fh). Holds trims for HS driver current, HS termination, squelch/disconnect thresholds, VBUS comparator thresholds, PLL/CDR bias and LDO; uses shadow registers with an update strobe and safe reset defaults. The register map must be agreed with the analog team. ✅ 2026-11-11: `usb_afe_trim_regs` at 30h–3Fh with the spec 6 field list as a proposal (widths and defaults wait for I11 / Q11), plus TEST (ATB select, analog loopback), PWR_STAT and lol_clr; `tb_usb_afe_trim_regs`. |
| 6.5 | **Isolation / level-shift control**: `iso_en` / `ls_en` driven by the power sequencer. ✅ 2026-11-11: `iso_en` (AFE pin) and `iso_en_b` (digital, asynchronous assert; `iso_en_c` on `clk60` since Plan_60MHz.md P7) from `usb_pwr_seq`; `usb_ulpi_phy_top` takes `iso_en` for the termination control. A separate `ls_en` is not needed while every level shifter has its isolation clamp on `iso_en` (spec 1). |
| 6.6 | Extend `usb_ulpi_reg_file` with the vendor/extended registers from 6.4 and update its TB. ✅ 2026-11-11: vendor hook `vnd_*` in `usb_ulpi_reg_file`, checked in `tb_usb_ulpi_reg_file` (stub slave) and through the pins in `tb_usb_ulpi_phy_pads` (shadow model with the trim registers). |

### Phase 7 — DFT and test modes (S–M)

| ID | Task |
|---|---|
| 7.1 | **USB-IF test modes** (Test_J, Test_K, Test_SE0_NAK, Test_Packet): in ULPI the Link drives these with OpMode and TXCMDs. Verify the PHY transmits them correctly (Test_Packet = the full 53-byte pattern from USB 2.0 §7.1.20). |
| 7.2 | **Digital loopback**: TX → RX in the AFE interface, bypassing the analog blocks, selected by a vendor register. |
| 7.3 | **Analog test mux control** (`atb_sel`) and scan isolation at the boundary. |
| 7.4 | Scan readiness: no async logic apart from reset, a test-mode override for internal clock gates and generated resets, and a documented scan-mode port. |
| 7.5 | Optional BIST: PRBS packet generator / checker over the loopback path. |
| 7.6 | **NAND-tree test mode** for the pads: switch all BBSUD8F cells to input mode (EN = 1) under a test-mode input and bring `nand_tree_out` to a test pin or the test mux. Add a TB that toggles every pad pin and checks the chain. The chain already exists in `usb_ulpi_phy_pads`. |

### Phase 8 — Top level and system verification (L)

| ID | Task |
|---|---|
| 8.1 | **`usb_phy_ulpi_digital`** top level: `usb_ulpi_phy_top` + RX datapath + line state + mode/termination + OTG + clock/reset/power + AFE interface + DFT, with the analog-side ports named as in the `afe_interface` diagram (`TXD_A`, `RXD_A`, `PLL_EN`, …). Retire `usb_ulpi_tx_top` or keep it only for its TB. `usb_ulpi_phy_pads` then wraps this top level instead of `usb_ulpi_phy_top`, and `tb_usb_ulpi_phy_pads` moves along with it. 2026-11-16: `AFE/ams/ams_ulpi_phy.v` is a testbench assembly of most of this wiring (ULPI top + `usb_afe_tx_if8` / `usb_tx_piso` + `usb_afe_rx_if` + `usb_rx_datapath` + `usb_rx_status_sync` + `usb_line_state` + `usb_clk_gen`, pad reset synchronizers, trims from the vendor registers; without OTG / power sequencer / lock detector / DFT); `tb_ams_mouse_shadow` enumerates a low-speed mouse through it end to end over ULPI, a starting point for 8.1. **2026-12-07 (done, without OTG / low power / DFT controller):** `usb_phy_ulpi_digital` is the synthesizable top of the whole digital half without pads: `usb_ulpi_phy_top` + `usb_afe_tx_if8` / `usb_tx_piso` + `usb_afe_rx_if` + `usb_rx_datapath` + `usb_rx_status_sync` + `usb_line_state` + `usb_clk_gen` + `usb_pwr_seq` + `usb_pll_lock_det`. Core reset = RESETB or `core_rst_n_c` of the sequencer (2-FF on `clk60`), `bit_rst_n` behind it; `iso_en_c` clamps TX / masks HS RX, `afe_en_c` enables HS RX and the RX datapath, `dir_hold_c` holds DIR (also ORed into the DIR output, so it acts while the core is in reset with `clk60` stopped: the first chip-level test showed DIR = 0 during power-up without it). Low power is not implemented, so the sequencer's `susp_req` / `clk_susp` / `wake` are tied to 0; status filter lengths are parameters (`SQ_FLT` 1, `DISC_FLT` 0, `VB_FLT` 0) until 6.4. The pad cells moved unchanged into `usb_ulpi_pad_ring`; `usb_phy_ulpi_chip` = pad ring + `usb_phy_ulpi_digital` is the chip top. `usb_ulpi_phy_pads` (pad ring + `usb_ulpi_phy_top`) stays as the register-level test top of `tb_usb_ulpi_phy_pads` (unchanged), instead of wrapping the new top. `AFE/ams/ams_ulpi_phy.v` is now a thin wrapper of `usb_phy_ulpi_digital` (pad delays, 24 MHz REF_DIG, supplies good, VBUS present), so `tb_ams_mouse(_shadow)` / `tb_ams_msc(_shadow)` run through the real top including power-up and PLL lock (core released 57 µs after `por_n`; the device models now attach at 100 µs instead of 20 µs). New `tb_usb_phy_ulpi_chip` (35 checks): power-up order, DIR held / CLK quiet until lock, 60 MHz CLK pin, registers and PWR_STAT through the pads, HS / FS / host mode → RX_EN / CDR_EN / pulls, FS receivers → LineState, VBUS / ID → Interrupt Status, an FS packet → `fs_oe`, RESETB, supply loss and second power-up. Synthesis: 1519 flops (`clk60` 1041, `clk_bit` 165, `clk_rxw` 148, `clk_rx` 111, `ref_clk` 54). STA: the SDC's `usb_net_driver` now also finds `clk_rxw` one hierarchy level down (it was silently not created), the core reset into the other clocks' reset synchronizers is cut (CDC by design), and the new AFE inputs are asynchronous; the remaining violations are high fan-out nets that were ideal ports in the standalone tops (`Plan_60MHz.md` P9-O7). 2026-11-20: `tb_ams_msc_shadow` does the same at full speed with a mass-storage device (enumeration + BOT, READ(10) of 512 B). The LineState RXCMDs the PHY sends while its own FS packet is still on the line after STP, ending with SE0 then J, are what ULPI 1.1 requires (§3.8.1.3, Figure 12: "Other FS/LS RX CMD's can occur here", then the EOP RXCMDs); the §3.8.2.2 "single RX CMD update" covers only the time the Link drives the bus, which `usb_ulpi_bus_owner` already honours (no bus grab while `usb_tx_holding` is busy). Checked 2026-11-20; holding those RXCMDs would suppress the mandatory EOP RXCMD. |
| 8.2 | **System testbench**: ULPI Link model (extended from the existing one with RX, chirp, suspend), an AFE behavioural model (driver/receiver, squelch, CDR with jitter and ppm offset, comparators), and a USB host/device line model at DP/DM. |
| 8.3 | Scenarios: power-up; register access; device attach and HS handshake; bulk-style HS/FS/LS TX and RX at full rate; back-to-back packets with minimum inter-packet gap; RX overrun; Link STP abort; TX underrun; suspend/resume and remote wakeup; reset; disconnect; OTG session and ID change; all test modes; soft reset. |
| 8.4 | Protocol checkers: ULPI timing (turnaround, NXT/DIR rules, RXCMD on every change) and USB line encoding (SYNC, stuffing, EOP, inter-packet gaps) as assertions in the TBs. |
| 8.5 | Optional interoperability check: run the RTL on an FPGA with an external ULPI Link (e.g. a soft USB controller), using a simple FPGA transceiver model for FS/LS. |

### Phase 9 — Implementation readiness and documentation (M)

| ID | Task |
|---|---|
| 9.1 | Started 2026-11-14 (Plan_60MHz.md P1): `constraints/usb_phy.sdc` skeleton (clocks, generated `clk60` / `clkout`, 60↔480 multicycles, async groups) and `run_sta.sh` (OpenSTA, delay mapping without X0 cells, baseline in Plan_60MHz.md 8.2); I/O, AFE pin, synchronizer and Gray-FIFO constraints still open. Timing constraints (SDC): `clk_bit` 480 MHz, `ce60` multicycle paths (8 cycles), recovered RX clock, false paths through the synchronizers, ULPI output timing relative to `CLKOUT`, including the BBSUD8F pad delays. The core samples the ULPI inputs on the `clk60` edge half a `clk_bit` period (≈ 1 ns) after the CLKOUT edge (as modelled in `tb_usb_ulpi_phy_pads`), so the Link hold time must cover that offset; check it against the ULPI 1.1 / USB3320 I/O timing. 2026-11-15 (P8): consolidated slow / typ / fast results per top in `DOC/afe_interface_spec.md` 7.2; the full SDC (I/O, synchronizers, Gray FIFO, the `clk60` → `usb_tx_piso` clamp path) is `Plan_60MHz.md` P9. 2026-11-15 (P9): full SDC done (ULPI I/O with placeholder pad delays and the ULPI 1.1 numbers, AFE pins, `clk_rx` ↔ `clk60`, `clk_rx` reset multicycle); pad and CDR delays still to be replaced by real values. CLKOUT launch: `usb_clk_gen` `CKO_LEAD` = 2 (rising-edge flop 2 `clk_bit` cycles before E0); with the placeholder pad delays ULPI input setup +1.23 / hold +0.6 ns (slow / fast), the only lead that meets all four checks (`Plan_60MHz.md` 8.11). |
| 9.2 | CDC review of every crossing (elastic buffer, status synchronizers, reset synchronizers), with a CDC tool if available. |
| 9.3 | Synthesis to the target library: 480 MHz timing closure on the bit-rate paths (serializer, stuffer, RX front end), area and power. 2026-11-15: after `Plan_60MHz.md` P1–P8 the bit-rate paths are only the islands (PISO, FS/LS sampler, captures, `usb_clk_gen`, lock-detector word, `clk_rx` front end / SIPO); unsized, they fail the slow corner by ≤ 0.5 ns (flop + one gate, K8) and by up to 2.3 ns on unbuffered reset / strobe fan-out; typ / fast pass (`DOC/afe_interface_spec.md` 7.2). Closure needs gate sizing / buffering (a real synthesis flow or OpenROAD `repair_timing`). 2026-11-15 (P9): sized STA (`run_sta.sh` default) plus RTL fan-out / reset fixes: typ / fast close everywhere; slow misses by ≤ 0.40 ns on the islands only (one gate per flop, library floor); the ULPI I/O meets after the CLKOUT lead change (`Plan_60MHz.md` 8.11). The islands need physical optimization (useful skew, per-path sizing). P9 closed as partly done: open items P9-O1 … P9-O6 (`Plan_60MHz.md` 8.11) carry the rest of 9.3 (island timing, real pad / CDR delays, CTS, parasitics). |
| 9.4 | Update the module header specs, `CLAUDE.md`, `README.md` and `usb_phy_ulpi_digital_description.md` (decisions D1–D6, final hierarchy); interface spec for the analog team (signal list, timing, reset values). |

---

## 5. Order and dependencies

```
Phase 0 ─┐
         ├─► Phase 1 (TX complete) ─► Phase 2 (RX) ─┐
         │                                          ├─► Phase 8 (top + system TB) ─► Phase 9
         ├─► Phase 3 (line state / mode) ───────────┤
         ├─► Phase 4 (OTG / VBUS) ──────────────────┤
         ├─► Phase 5 (clock / reset / power) ───────┤
         └─► Phase 6 (AFE interface) ─► Phase 7 ────┘
```

- **Phase 1A** is done apart from D8. The system TB (8.2) should reuse the strict Link model of `tb_usb_ulpi_phy_pads`.
- **Critical path:** Phase 1 → Phase 2 → Phase 8. Phase 1 comes first because it unblocks the three integration TBs that already exist.
- Phases 3–6 depend only on Phase 0 and the existing register file, so they can run in parallel with Phase 2.
- The AFE integration (`AFE_INTEGRATION_PLAN.md`, A0–A9) runs alongside Phases 3–8; its interface spec (A0) should be frozen before 6.1–6.4 and 8.1 start.
- Decisions **D1/D2** are needed before Phase 2.1/2.6; **D3/D4** before Phase 3.4/3.5; the trim register map (6.4) needs input from the analog team.

## 6. Milestones

| Milestone | Content | Exit criterion |
|---|---|---|
| **M1 — TX complete** | Phases 0 + 1 | All TBs pass via `make test`; lint clean. Phase 1 done. Phase 0: 0.1 and 0.3 done 2026-11-10, 0.2 (lint cleanup) and 0.4 open. |
| **M2 — Data loopback** | Phase 2 | TX → RX loopback passes for HS/FS/LS with jitter, ppm offset and injected errors. ✅ Reached 2026-11-08 (`tb_usb_rx_datapath`; ppm offset, lost SYNC bits, D+/D− skew and injected errors; bit-level jitter is left to the analog CDR). |
| **M3 — Enumerable PHY** | Phases 3 + 4 + core of 5 (reset, `ce60`, soft reset) | The system TB runs attach → HS handshake → HS traffic → reset. |
| **M4 — Feature complete** | Rest of Phase 5, Phases 6 + 7 + 8.1 | Low-power mode, test modes, trim registers and the full top level, verified in the system TB. |
| **M5 — Implementation ready** | Phase 8 complete + Phase 9 | All scenarios pass; constraints, CDC review and synthesis results done; documentation updated. |

## 7. Risks

| Risk | Impact | Mitigation |
|---|---|---|
| The CDR output format is not defined yet (D1) | Rework of the RX front end and elastic buffer | Agree on the interface with the analog team (`AFE_INTEGRATION_PLAN.md` A0, I1 / I2); keep the RX front end a separate, swappable module. |
| 480 MHz timing on the serializer / stuffer / RX front end | Synthesis fails at the target node | Keep bit-rate logic minimal (the existing serializer is already structured this way). `run_synth.sh` already maps onto the xh018 library. A first estimate (2026-11-10, `DOC/afe_interface_spec.md` 7.2) shows the per-bit HS RX chain does not close at the slow corner; the likely fix is a 1:4 demultiplexed CDR output (`AFE_INTEGRATION_PLAN.md` I12). Add a real STA (OpenSTA, with the `ce60` multicycle paths) before 9.3. 2026-11-14: OpenSTA baseline done (Plan_60MHz.md 8.2): unsized, the ULPI core has ≈ 17 ns paths and most per-bit modules fail at the slow corner; the chosen fix is the 60 MHz core of `Plan_60MHz.md` (D10). Even the remaining 480 MHz islands are marginal at the slow corner (Plan K8). |
| Ambiguous ULPI 1.1 / UTMI+ details (OpMode `10`/`11` framing, low-power pin mapping, soft-reset scope) | Wrong behaviour with real Links | Check every point against the ULPI 1.1 spec and the USB3320 datasheet in `DOC/`; record each decision in the module header. |
| Link model and DUT built from the same interpretation of the spec | Shared misunderstanding passes the tests | Cross-check against the USB3320 datasheet waveforms; FPGA test with a real Link core (8.5). |
| X-FAB PDK files are confidential and the repository is public | The pad TB and library synthesis can't run in CI or on clones without the PDK; files could be published by accident | Keep all PDK files in the local `X-FAB/` directory, which `.gitignore` excludes; run the pad TB and library synthesis locally (or on a private CI runner with the PDK); never force-add them. |
| Icarus Verilog limits (no SystemVerilog assertions or coverage) | Weaker verification | Keep Verilog-2005 checkers in the TBs; optionally add Verilator for speed and lint. |

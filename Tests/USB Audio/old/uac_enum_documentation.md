# USB Audio Interface Enumeration Testbench: ULPI / USB3320 / UM2-style Device

## 1. Purpose and status

This package provides a simulation environment that enumerates an entry-level USB audio interface (modelled after the Behringer U-PHORIA UM2: 2 in / 2 out, 16-bit, 48 kHz, USB Audio Class 1.0, full-speed) over a USB bus. The host side is a ULPI link BFM (`ulpi_link_bfm`, from `ulpi_tb_template.v`) talking to a behavioural USB3320 PHY. The device side is a behavioural audio-class device with a Verilog-AMS / Verilog-A analog front end.

**Verification status. Please read.** No Verilog, Verilog-AMS or SPICE simulator was available in the authoring environment, so none of the code has been compiled or simulated. What was checked: the CRC5/CRC16 algorithms against known USB vectors (Python), the descriptor byte counts by hand, and every BFM task/function name used by the testbench against the template. Expect to fix small tool-specific syntax issues on the first compile. Section 9 lists the places most likely to need attention.

**Device fidelity.** The descriptors are representative of a UAC1 2x2 interface, not a dump of a real UM2. The default vendor ID is Behringer's (0x1397); the product ID (0x0000) is a placeholder. Replace both with the values from `lsusb -v` of your own unit if you need an exact match. The real UM2 also exposes more than this model does (user reports suggest an additional HID interface for the volume buttons); the model omits HID.

## 2. Architecture

```
   +-------------------+  ULPI 60 MHz   +------------------+   D+ / D-    +----------------+
   |  ulpi_link_bfm    |<-------------->|  usb3320_phy     |<===========>|  uac_device    |
   |  (template)       |  clk,dir,nxt,  |  core + AFE      |  (+usb_cable |  core + AFE    |
   |  + host stack in  |  stp,data[7:0] |  host-mode FS    |   in AMS)    |  UM2-style UAC1|
   |  tb_uac_enum.v    |                |  15k pull-downs  |              |  1.5k pull-up  |
   +-------------------+                +--------+---------+              +--------+-------+
                                                 | DrvVbus                         | VBUS
                                                 +----------------------> 5 V ----+
```

Two build flavours share all protocol code:

| Flavour | Line front end | Nets | Needs |
|---|---|---|---|
| Digital (default) | `usb_fs_afe_dig.v`: strength-resolved wires (strong driver, `pull1` for 1.5k, `weak0` for 15k) | `wire` | any Verilog-2001/2005 simulator |
| AMS (`+define+USB_AMS`) | `usb_fs_afe.vams` + Verilog-A blocks, `usb_cable.va`, `usb_vbus_src.va` | `electrical` | mixed-signal simulator |

### File list

| File | Role |
|---|---|
| `model/ulpi_defs.vh` | Constants required by the template (TXCMD macros, PIDs, register addresses). The template `include`s this file but does not ship it. |
| `model/usb_defs.vh`, `model/usb_crc.vh` | USB constants; CRC5/CRC16 functions (included inside modules). |
| `model/usb3320_phy_core.v` | Behavioural USB3320 (ULPI side + FS line encoder/decoder). |
| `model/uac_dev_core.v` | Device protocol engine: SIE, EP0, descriptors, UAC1 requests, isochronous endpoints. |
| `model/usb_fs_afe_dig.v` | Digital stand-in for the analog front end. |
| `ams/*.va`, `ams/usb_fs_afe.vams` | Verilog-A analog blocks and the Verilog-AMS wrapper. |
| `top/usb3320_phy.v`, `top/uac_device.v` | Wrappers selecting digital or AMS front end with `USB_AMS`. |
| `tb/ulpi_tb_template.v` | Your template, unmodified. |
| `tb/tb_uac_enum.v` | Enumeration testbench with a minimal USB host stack. |
| `sim/run_digital.sh`, `sim/files_ams.f` | Run script (Icarus) and AMS file list. |

## 3. Running

Digital (Icarus Verilog, untested here):

```
cd uac_enum && ./sim/run_digital.sh
```

The script compiles with `-g2012 -I model -I tb`, runs `vvp`, and checks the log for `ENUMERATION TESTBENCH PASSED`. Add `-DDUMP_VCD` to get a waveform.

AMS: compile `sim/files_ams.f` with your simulator's AMS switches and include paths `../model` and `../tb`. All `.v` files that contain the `USB_AMS` branch must be compiled as Verilog-AMS. Suggested analog settings: transient step 1 ns or a `maxstep` of about 2 ns while packets are active, `reltol` 1e-3. These are starting values, not validated ones.

Testbench parameters (`tb_uac_enum`): `FAST` (default 1) shortens debounce, reset and recovery times. The USB specification asks for 100 ms debounce, at least 10 ms reset and 10 ms recovery; with `FAST=0` the testbench uses 100 ms / about 10 ms / 10 ms. `DUT_VID`/`DUT_PID` must match the device parameters.

## 4. Timing model

* ULPI clock 60 MHz (`CLK_HALF` = 8.333 ns). One full-speed bit (12 Mbit/s) equals exactly 5 ULPI clocks (83.33 ns).
* The Link samples at the rising edge; the PHY outputs change `TCQ` (1 ns) after the edge, implemented with delayed continuous assignments, so there are no simulation races.
* The device uses `#`-delays: it detects the K of SOP, waits half a bit, then samples every 83.3333 ns. The PHY receiver samples the line at the ULPI clock and re-aligns its bit phase on every line transition (sample point about 2.5 clocks after an edge).
* Response turnaround of the device: `RESP_BITS` = 3 bit times after the J of the host EOP.
* Minimum gap between PHY transmits: `TX_IPG_CLK` = 20 clocks (4 bit times). The Link BFM must therefore be instantiated with a larger `NXT_TIMEOUT` (the testbench uses 4000).

## 5. Module reference

### 5.1 `usb3320_phy_core`

Behavioural USB3320 in host mode. One clocked block, blocking assignments, three sections in this order: RX engine, ULPI FSM, TX engine. The order matters: the ULPI FSM must read the previous value of `nxt_r` before the TX engine sets it again.

**Ports.** ULPI: `clk` (output, generated), `data[7:0]`, `dir`, `nxt`, `stp`. Line side: `tx_dp`, `tx_dm`, `tx_oe`, `rx_dp`, `rx_dm`, `pd_dp_en`, `pd_dm_en`, `drv_vbus`.

**Parameters.**

| Parameter | Default | Meaning |
|---|---|---|
| `TCQ` | 1.0 ns | clock-to-output delay |
| `CLK_HALF` | 8.333 ns | half period of the 60 MHz clock |
| `NXT_WAIT` | 0 | wait states before `nxt` for a TXCMD |
| `TX_IPG_CLK` | 20 | minimum clocks between transmissions |
| `VBUS_DLY_CLK` | 600 | clocks from DrvVbus to VbusValid (10 us) |
| `DEBOUNCE_CLK` | 30 | LineState stable time before an RXCMD is sent |

**Registers.** Immediate and extended read/write with the template's timing, plus set/clear aliases. Read-only: 0x00-0x03 (ID registers: 0x0424 / 0x0007), 0x13-0x15. FunctionControl resets to 0x41, OTG_CTRL to 0x06. USB_INT_STATUS (0x13) is computed from the modelled VBUS and line state; the interrupt latch and enable registers are plain storage without interrupt behaviour.

**Transmit.**

* `TXCMD(pid)`: SYNC, PID with check nibble, Link data (CRC supplied by the Link), bit stuffing (also before EOP), EOP = SE0, SE0, J.
* `TXCMD NOPID`, OpMode 00: SYNC then raw bytes (the Link supplies the PID).
* `TXCMD NOPID`, OpMode 10: raw bits without NRZI or stuffing; a 0 bit drives SE0, a 1 bit drives J. This is how the testbench generates a bus reset. **This mapping is a modelling assumption and is not taken from the USB3320 datasheet.**
* One byte of buffering: `nxt` pulses for one clock per accepted byte. An underrun prints an error and sets `underrun`.

**Receive.** Detects K, hunts SYNC, NRZI-decodes, removes stuff bits, pushes bytes into an 8-deep FIFO. The ULPI side then performs: `dir`=1, turnaround cycle, RXCMD (RxActive=1), PID and data bytes with `nxt`=1 (RXCMD with RxActive=1 in gaps), RXCMD (RxActive=0), `dir`=0. Stuff errors are reported with an RxError RXCMD. The PID byte is the first delivered byte, so `rx_len` in the Link BFM includes it.

**Status RXCMDs.** A LineState or VbusState change while idle, stable for `DEBOUNCE_CLK`, produces a standalone RXCMD. Not modelled: PLL start-up (`dir` high after reset), HS chirp, suspend/resume, OTG ID, carkit.

### 5.2 `uac_dev_core`

Behavioural full-speed device on logic-level lines.

**Parameters.** `VID`, `PID`, `BIT_NS` (83.3333), `RESP_BITS` (3), `ATTACH_NS` (2000), `VERBOSE`.

**Ports.** `vbus_ok`, `rx_dp`, `rx_dm`, `tx_dp`, `tx_dm`, `tx_oe`, `pullup_en`.

**Behaviour.**

* Attach: after VBUS is valid plus `ATTACH_NS`, `pullup_en`=1. A bus reset is an SE0 of at least 2.5 us while connected; it clears address, configuration and alternate settings.
* SIE receive: SYNC hunt, NRZI decode, unstuffing, PID check, CRC5 on tokens, CRC16 on data; bad packets are dropped without response.
* SIE transmit: SYNC, NRZI, stuffing, CRC16, EOP.
* Control endpoint (max packet 64): GET_STATUS, CLEAR/SET_FEATURE (accepted), SET_ADDRESS (applied after the status stage), GET_DESCRIPTOR (device, configuration, strings 0-2; anything else including device-qualifier gets STALL), GET/SET_CONFIGURATION, GET/SET_INTERFACE. Data toggling starts with DATA1 in the data stage.
* Audio class: sampling-frequency SET_CUR/GET_CUR on the endpoints (48 kHz only, other rates STALL), MUTE SET_CUR/GET_CUR on feature unit 2.
* Isochronous: IN endpoint 0x81 returns 192 bytes of DATA0 with a counter pattern when configuration 1 and interface 1 alternate 1 are active. OUT endpoint 0x01 counts packets and bytes (`iso_out_cnt`, `iso_out_bytes`) when interface 2 alternate 1 is active. Inactive endpoints stay silent.

**Descriptor set.**

| Item | Content |
|---|---|
| Device | bcdUSB 2.00, class 0/0/0, EP0 max packet 64, 1 configuration, strings: 1 = "BEHRINGER", 2 = "UM2 Audio (sim model)", no serial |
| Configuration | 184 bytes, 3 interfaces, bus powered, 500 mA |
| IF0 AudioControl | header (IF1, IF2); input terminal 1 (microphone, 2 ch); feature unit 2 (mute); output terminal 3 (USB streaming); input terminal 4 (USB streaming); output terminal 5 (headphones). Class-specific length 62 |
| IF1 capture | alt 0 no endpoint; alt 1: 2 ch, 16 bit, 48 kHz, endpoint 0x81, isochronous asynchronous, 192 bytes, interval 1 |
| IF2 playback | alt 0 no endpoint; alt 1: same format, endpoint 0x01, isochronous adaptive, 192 bytes |

`wTotalLength` and the class-specific header length are patched automatically by the ROM builder.

### 5.3 Analog and mixed-signal blocks

| Module | Type | Function |
|---|---|---|
| `usb_fs_driver` | Verilog-A | Per-line Thevenin source: 0 / `vhigh` (3.3 V), source resistance `rout` (36 ohm), rise/fall 8 ns, high-impedance when disabled. |
| `usb_fs_receiver` | Verilog-A | Single-ended receivers with hysteresis (1.4 V +/- 0.1 V) and a differential receiver (+/- 200 mV). Outputs are 0/1 V. |
| `usb_pullup` | Verilog-A | Switched 1.5 kohm from D+ to 3.3 V. |
| `usb_pulldown` | Verilog-A | Switched 15 kohm to ground (one per line). |
| `usb_cable` | Verilog-A | Lumped pi section per conductor: R 0.3 ohm, L 225 nH, C 111 pF total (Z0 about 45 ohm, about 5 ns). No crosstalk. |
| `usb_vbus_src` | Verilog-A | 5 V supply with 50 us ramp. |
| `usb_fs_afe` | Verilog-AMS | Wrapper: logic to electrical with `transition()`, instantiates the Verilog-A blocks, electrical to logic with `above()` events. Used for both host and device (`pu_en` or `pd_*_en` select the role). |

Logic-to-analog and analog-to-logic conversion is done explicitly inside `usb_fs_afe`, so no connect-module rules are required; the Verilog-A files contain only electrical ports.

### 5.4 Wrappers

`usb3320_phy` and `uac_device` instantiate the core plus the selected front end. With `USB_AMS`, `dp`, `dm` and `vbus` are `electrical`; the PHY drives VBUS through `usb_vbus_src`, and the device derives `vbus_ok` from a 4.0 V comparator. In digital mode VBUS is a wire.

## 6. Testbench `tb_uac_enum`

Host stack tasks (built on the template's `link_tx_packet` and receive monitor): `send_token`, `send_sof`, `send_data` (appends CRC16), `send_hs`, `wait_rx`, `expect_hs`, `take_data` (checks PID and CRC16), `ctl_setup`, `ctl_in_data`, `ctl_read`, `ctl_write`, `ctl_status_in/out`, `bus_reset`, `wait_attach`, `parse_cfg`.

Result codes of the control helpers: 0 = OK, 1 = device STALLed, 2 = timeout or protocol error.

| Step | Action | Checks |
|---|---|---|
| 1 | Read PHY ID, scratch write/set/clear | VID 0x0424, PID 0x0007, scratch value 0x0F |
| 2 | FuncCtrl 0x45, OTG_CTRL 0x26 (pull-downs + DrvVbus), wait for LineState J and VbusValid | attach detected |
| 3 | Debounce, bus reset (OpMode 10 + zeros), recovery, SOF | device saw reset |
| 4 | GET_DESCRIPTOR(device, 8) at address 0 | bLength 18, type, bMaxPacketSize0 = 64 |
| 5 | SET_ADDRESS(5), wait, switch address | device address 5; token to address 0 is ignored |
| 6 | GET_DESCRIPTOR(device, 18) | VID/PID, bcdUSB, 1 configuration |
| 7 | Configuration descriptor (9 bytes, then full length), walk the chain | chain ends at wTotalLength, 3 interfaces, 5 interface descriptors, 2 endpoints |
| 8 | Strings 0, 1, 2 (printed); device-qualifier | qualifier STALLs |
| 9 | SET/GET_CONFIGURATION, SET/GET_INTERFACE, invalid interface | value read-backs, STALL on invalid |
| 10 | UAC1: sampling frequency 48 kHz set/get, 44.1 kHz rejected, mute set/get | values, STALL on unsupported rate |
| 11 | Isochronous IN (192 bytes, CRC, counter pattern) and OUT (192 bytes) | packet size, CRC, device counters |

The test ends with `*** ENUMERATION TESTBENCH PASSED ***` or `FAILED (n errors)`; the error count includes the template's `err_cnt` and PHY TX underruns. A global timeout of 40 ms (`FAST=1`) guards against hangs.

## 7. Verification already done

* CRC5 for (addr 0, ep 0) = 0x02 and (addr 1, ep 0) = 0x1D; CRC16 of `80 06 00 01 00 00 40 00` = `DD 94` and of `... 12 00` = `E0 F4`; CRC16 of an empty payload = 0.
* Configuration length: 9 + 9 + 62 + 52 + 52 = 184 bytes.
* Template task and function names used by the testbench exist (`link_check_reg`, `link_reg_write`, `link_idle`, `link_tx_packet`, `rx_buf`, `rx_len`, `rx_pkt_cnt`, `last_rxcmd`, `rxcmd_linestate`, `rxcmd_vbusstate`, `err_cnt`, parameters `NXT_TIMEOUT`, `TX_MAX`, `RX_MAX`).

## 8. Assumptions and limitations

* Full-speed only; no high-speed chirp, no low-speed, no suspend/resume, no hubs.
* The USB3320 model covers the behaviour needed for host-mode enumeration. Its register reset values and product ID are from memory of the datasheet; check them before relying on them.
* Bus reset through raw mode (0 bit = SE0) is an assumption (see 5.1).
* The PHY does not sense VBUS from the analog net; VbusValid is derived from `DrvVbus` plus a delay.
* The device does not check data toggles, does not retry lost handshakes, and has no volume controls, HID interface or feedback endpoint.
* Audio payload is a test pattern; no codec or clock-recovery behaviour.
* AMS accuracy: lumped cable, no crosstalk, ideal sources behind a resistor; edge rates follow the USB 2.0 limits but are not tuned to a specific silicon.

## 9. Likely first-compile issues

1. `assign (pull1, highz0) ...` strength syntax and real-valued delays in `assign #(TCQ)` (digital mode): some tools prefer an integer delay; change `TCQ` to 1 if needed.
2. `@(above(...))` inside digital `always` blocks in `usb_fs_afe.vams` and `uac_device.v`: if your tool rejects it, move the comparator into the Verilog-A receiver and add an A/D connect module.
3. Tools that treat `.v` files as plain Verilog will not accept the `USB_AMS` branch (`electrical`, `analog`); compile those files as Verilog-AMS.
4. Hierarchical task calls into `u_link` and references to `u_dev.u_core.*` assume the instance names used in the testbench.
5. Timing margin at the first RXCMD after attach and after reset: if the Link reports `dir` asserted during a transfer, raise `DEBOUNCE_CLK` or add idle time in the testbench.

## 10. Extending

* Real device values: edit `VID`/`PID` and the ROM builder in `uac_dev_core.v` (tasks `cb`, `as_if`, `s_add`).
* Add an HID interface: append interface and endpoint descriptors in the builder, raise `bNumInterfaces`, and add an interrupt IN endpoint handler in `handle_in`.
* More sample rates: extend the format descriptor (`bSamFreqType`, frequency list) and accept the rates in `apply_set`.
* Real cable or driver models: replace `usb_cable.va` and the `rout`, `tr`, `tf` parameters of `usb_fs_driver.va` with extracted values.

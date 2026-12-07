# USB audio (UAC1) full-speed test over ULPI (`tb_ams_uac`)

*Created 2026-12-07. Status: the Icarus shadow `tb_ams_uac_shadow` passes (162 checks, 0 errors, 2.26 ms simulated, about 130 s). The Spectre AMS top `AFE/ams/tb_ams_uac.vams` passes the static netlist check. It has not been run, because there is no AMS simulator on the development machine.*

Block diagram: [`tb_ams_uac_block_diagram.drawio`](tb_ams_uac_block_diagram.drawio). It has two pages, *Block diagram* and *Test sequence*. ADE XL file list: [`ams_uac_file_list.txt`](ams_uac_file_list.txt). The original draft is in [`old/`](old/).

## Purpose

This is a system test of the complete digital PHY with the Verilog-A AFE models, in **full-speed** mode. A USB host enumerates a **USB Audio Class 1.0 interface** (2 in / 2 out, 16 bit, 48 kHz, the layout of an entry-level USB audio interface). It then sends the Audio Class requests and streams isochronous packets. The host is a ULPI Link model plus a host sequence; the device is the Verilog-A model `usb_fs_uac.va`. Every packet makes the full round trip:

```
Link --TX CMD/data--> ULPI core --> TX datapath (stuff, NRZI, serialize) --> usb_afe_tx_if8 / usb_tx_piso
     --> afe_transceiver --> DP/DM --> usb_fs_uac
usb_fs_uac --> DP/DM --> afe_transceiver (FS receivers) --> usb_afe_rx_if --> usb_rx_datapath
     (FS sampler, DPLL, decoder8) --> RX FIFO / RXCMD --> ULPI --> Link
```

The setup is the same as the mass-storage test (`tb_ams_msc`), with the device and the host sequence changed. Compared with that test, this one adds:
- **Packets of 192 + 3 bytes in both directions.** These are three times the largest packets of the MSC test (64 B). They stress the TX holding / NXT pacing, the FS DPLL over long packets (about 1700 bits without a SYNC), and the RX FIFO.
- **Isochronous transfers:** DATA0 only, no handshake, so the host must not wait for an ACK.
- **Byte-exact loopback.** Each byte goes Link → PHY TX → line → device → line → PHY RX → Link. A bit error anywhere on the way is caught; a mutation that flips one bit of the looped-back data fails the test.
- **Control writes** with a data stage (UAC SET_CUR), and **STALL handling** in the data stage (device qualifier) and in the status stage (unsupported sampling rate).
- **A three-packet control read** (the 184-byte configuration descriptor).

## Files

| File | Role |
|---|---|
| `usb_fs_uac.va` | The device, Verilog-A (Spectre AMS) |
| `fs_uac_bm.v` | The same device as an event-driven Icarus model (Norton pairs on `afe_line_bm`), used by the shadow |
| `gen_uac_models.py` | **Generates both models** from one protocol engine and one set of descriptor tables, so they cannot drift apart. Edit the generator and re-run `python3 "Tests/USB Audio/gen_uac_models.py"`; do not edit the two models by hand |
| `AFE/ams/ams_uac_seq.vh` | Host sequence, host tasks, checks (shared by both tops) |
| `AFE/ams/tb_ams_uac.vams`, `AFE/ams/amscf_uac.scs` | Spectre AMS top and its analog control file |
| `tb_ams_uac_shadow.v` (repository root) | Icarus shadow, run by `./run_tests.sh` |
| `ams_uac_file_list.txt` | File list and setup for Cadence ADE XL |
| `tb_ams_uac_block_diagram.drawio` | Block diagram and test-sequence diagram |
| `old/` | The original draft: its own behavioural USB3320 model and UAC device, never compiled. Kept for reference; not used by the test |

## The device model (`usb_fs_uac`)

- **Line interface and engine:** the same as `usb_fs_msc`. There is a 1.5 kΩ D+ pull-up after `t_attach` (the testbench sets 100 µs, after the PHY power-up). The receiver samples 8× with transition re-sync, then does NRZI decoding, un-stuffing, and EOP and bus-reset detection. The driver has `rdrv` = 36 Ω and edges of `trf` = 8 ns. The engine checks the CRC16 of every host DATA packet.
- **Descriptors:**
  - Device: USB 2.00, class defined in the interface, EP0 64 B, VID 1234h, PID 5682h, strings 1 "ACME" and 2 "VA FS Audio 2x2".
  - Configuration (184 B), interface 0, AudioControl: IT1 microphone → FU2 mute → OT3 USB streaming, and IT4 USB streaming → OT5 headphones.
  - Configuration, interface 1, AudioStreaming capture: alt 0, and alt 1 with EP 81h, isochronous asynchronous, 192 B.
  - Configuration, interface 2, AudioStreaming playback: alt 0, and alt 1 with EP 01h, isochronous adaptive, 192 B.
  - Both streaming interfaces use Type I PCM, 2 channels, 16 bit, 48 kHz.
  - The layout follows the draft (`old/uac_dev_core.v`). The draft's Behringer VID was replaced by the neutral 1234h used by the other test devices.
- **Endpoint 0:**
  - GET_DESCRIPTOR: device, configuration, strings 0–2. Any other descriptor type (including the device qualifier) STALLs.
  - Standard requests: GET_STATUS, SET_ADDRESS, SET / GET_CONFIGURATION, SET / GET_INTERFACE, and CLEAR / SET_FEATURE (accepted).
  - UAC1 requests: SET_CUR / GET_CUR of the endpoint sampling frequency (48 kHz only; another rate STALLs the status stage) and of the FU2 master mute.
  - Any other request STALLs.
- **Isochronous OUT (EP1, interface 2 alt 1):** the device sends no handshake. It stores a packet with a good CRC16 (the loopback buffer) and drops and counts a packet with a bad CRC16.
- **Isochronous IN (EP1, interface 1 alt 1):**
  - The device answers with DATA0 and expects no handshake.
  - The payload is the last OUT packet, if one arrived since the previous IN (as if line out were cabled to line in). Otherwise it is 192 bytes of `(n + seq) & FFh`, where `seq` counts the IN packets.
  - While interface 1 is in alt 0, the device does not respond.
- **Not modelled:** SOF timing and feedback, suspend, volume control, HID, clock recovery, and the codec. The audio payload is a test pattern or the loopback.

## Test sequence

| # | Step | What is checked |
|---|---|---|
| 1 | Power-up, RESETB | Vendor ID 0424h, Product ID 0007h, scratch register |
| 2 | Host mode: OTG Control 66h, Function Control 45h (FS) | LineState SE0 before attach, J after the D+ pull-up and after the debounce; line DP 2.7–3.4 V, DM < 0.3 V |
| 3 | Bus reset: Function Control 50h for 10 µs | SE0 on the line; the device reports the reset; J again after recovery |
| 4 | GET_DESCRIPTOR(device, 8) at address 0, SET_ADDRESS(5) | SETUP ACK, CRC16, DATA toggle, status stages; bMaxPacketSize0 = 64; the device takes address 5 |
| 5 | GET_DESCRIPTOR(device, 18) | bcdUSB 2.00, class 0, VID 1234h, PID 5682h, string indexes, one configuration |
| 6 | GET_DESCRIPTOR(device qualifier) | Data stage STALL (full-speed-only device) |
| 7 | GET_DESCRIPTOR(configuration, 9, then 184) | wTotalLength 184, 3 interfaces, bus powered 500 mA; 3 data packets (64 + 64 + 56); the descriptor chain is walked: 5 interface descriptors, all class Audio, IF0 AudioControl, 2 AS_GENERAL, 2 FORMAT_TYPE_I (2 ch, 16 bit, 48000 Hz), EP 81h async and 01h adaptive, both 192 B |
| 8 | String descriptors 0, 1, 2 | LANGID 0409h; "ACME"; "VA FS Audio 2x2" (UTF-16LE, length byte) |
| 9 | GET_STATUS, GET_CONFIGURATION, SET_CONFIGURATION(1), GET_CONFIGURATION | Status 0000h; configuration 0, then 1 |
| 10 | SET_INTERFACE(1, 1), SET_INTERFACE(2, 1), GET_INTERFACE(1 / 2) | Both alternate settings read back as 1 |
| 11 | UAC1 SET_CUR / GET_CUR sampling frequency | EP 81h set to 48000 Hz and read back; EP 01h set to 44100 Hz: the data stage is ACKed and the status stage STALLs; GET_CUR still returns 48000 Hz |
| 12 | UAC1 SET_CUR / GET_CUR mute (FU2, interface 0) | Mute 1 read back as 1, then 0 as 0 |
| 13 | Isochronous capture: 3 frames of SOF + IN EP1 | DATA0 with 192 B, CRC16, pattern `(n + seq) & FFh` for seq 0, 1, 2; the host sends no handshake |
| 14 | Isochronous playback: SOF + OUT EP1 + DATA0 with 192 B (stereo 16-bit PCM ramp), then IN EP1 | The device does not respond to the OUT; the next IN returns the 192 bytes unchanged |
| 15 | OUT EP1 with an inverted CRC16, then IN EP1 | The device drops the packet; the IN returns the pattern (seq 4), not the dropped data |
| 16 | SET_INTERFACE(1, 0), then IN EP1 | No response within 50 µs |
| 17 | Verdict | Sequence errors + Link BFM errors = 0 → `TEST PASSED` |

Times are scaled as in the MSC test: debounce, reset, recovery and SET_ADDRESS recovery are 10 µs each. SOFs go out once per control transfer and once per isochronous frame; frames are 5 µs apart instead of 1 ms. The watchdog stops the run with `TEST FAILED: timeout` after 20 ms.

## Differences from the draft in `old/`

- **DUT:** the draft had its own behavioural USB3320 model (`usb3320_phy_core.v`). This test uses this repository's PHY (`ams_ulpi_phy` = `usb_phy_ulpi_digital`) with the Verilog-A AFE models, or the `afe_*_bm` models in the shadow.
- **Device:** the draft's logic-level SIE (`uac_dev_core.v`, `#` delays) is replaced by an electrical model on DP / DM in the style of `usb_fs_msc`. The model comes as a Verilog-A file and an Icarus port, both generated from one source.
- **Link and host:** the shared `ulpi_link_bfm` with TX CMD retry, plus the host tasks of the MSC test.
- **Bus reset:** done with the 45 Ω terminations (Function Control 50h), as in the other system tests.
- **Results:** the result line uses the repository format.
- **Checks added beyond the draft:**
  - the descriptor-chain walk
  - the rejected rate verified to leave 48 kHz in place
  - byte-exact OUT → IN loopback
  - bad-CRC OUT drop
  - no response in alt 0
  - line levels

## TX CMD retries

The log shows about 74 `TX CMD ... aborted by PHY (dir), retry` lines, about one per FS packet from the device. These are legal ULPI aborts, retried by the Link model; they are not errors. `README_msc_test.md` in `Tests/USB mass-storage device/` explains them.

## Running

```sh
./run_tests.sh ams_uac                    # Icarus shadow (~130 s)
python3 AFE/ams/check_ams_netlist.py      # static check of the AMS netlist
AFE/ams/run_ams_tests.sh uac              # Spectre AMS (needs xrun)
python3 "Tests/USB Audio/gen_uac_models.py"   # after editing the device engine
```

For Cadence ADE XL, see `ams_uac_file_list.txt`.

### ngspice / OpenVAF

The device model and the AFE models are behavioural Verilog-A with analog events (`@(timer)`, `transition`, integer state machines, `$strobe`). OpenVAF (ngspice OSDI) compiles compact models only and does not support analog events (see `AFE/README.md`, "Simulator constructs"), so this test cannot run as ngspice + OpenVAF. The supported flows are the Icarus shadow, which runs the whole digital PHY and the sequence, and Spectre AMS.

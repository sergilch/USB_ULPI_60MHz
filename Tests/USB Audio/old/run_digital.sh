#!/bin/bash
# Pure-digital run (no analog solver) with Icarus Verilog.  UNTESTED in the
# authoring environment (no simulator was available) -- expect to fix small
# syntax/tool-specific issues on first compile.
set -e
cd "$(dirname "$0")/.."
iverilog -g2012 -Wall -I model -I tb -o sim/tb_uac_enum.vvp \
  model/usb3320_phy_core.v model/uac_dev_core.v model/usb_fs_afe_dig.v \
  top/usb3320_phy.v top/uac_device.v \
  tb/ulpi_tb_template.v tb/tb_uac_enum.v
vvp sim/tb_uac_enum.vvp | tee sim/run_digital.log
grep -q "ENUMERATION TESTBENCH PASSED" sim/run_digital.log

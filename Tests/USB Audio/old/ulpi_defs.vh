//=============================================================================
// ulpi_defs.vh  --  constants required by ulpi_tb_template.v
// (the template `include`s this file but does not ship it)
//=============================================================================
`ifndef ULPI_DEFS_VH
`define ULPI_DEFS_VH

// ---- TXCMD codes (Link -> PHY) ---------------------------------------------
`define ULPI_TXCMD_NOOP      8'h00
`define ULPI_TXCMD_NOPID     8'h40                          // transmit, no PID
`define ULPI_TXCMD_XMIT(p)   (8'h40 | {4'h0, (p)})          // transmit, PID p
`define ULPI_TXCMD_REGW(a)   (8'h80 | {2'b00, (a)})         // register write
`define ULPI_TXCMD_REGR(a)   (8'hC0 | {2'b00, (a)})         // register read
`define ULPI_TXCMD_EXT_REGW  8'h8F                          // extended write
`define ULPI_TXCMD_EXT_REGR  8'hCF                          // extended read

// ---- USB PIDs (4-bit value, check nibble added by the PHY) ------------------
`define ULPI_PID_OUT    4'h1
`define ULPI_PID_IN     4'h9
`define ULPI_PID_SOF    4'h5
`define ULPI_PID_SETUP  4'hD
`define ULPI_PID_DATA0  4'h3
`define ULPI_PID_DATA1  4'hB
`define ULPI_PID_ACK    4'h2
`define ULPI_PID_NAK    4'hA
`define ULPI_PID_STALL  4'hE

// ---- ULPI register addresses (USB3320 / ULPI 1.1) ---------------------------
`define ULPI_REG_VENDOR_ID_LOW    6'h00
`define ULPI_REG_VENDOR_ID_HIGH   6'h01
`define ULPI_REG_PRODUCT_ID_LOW   6'h02
`define ULPI_REG_PRODUCT_ID_HIGH  6'h03
`define ULPI_REG_FUNC_CTRL        6'h04
`define ULPI_REG_FUNC_CTRL_SET    6'h05
`define ULPI_REG_FUNC_CTRL_CLR    6'h06
`define ULPI_REG_IFC_CTRL         6'h07
`define ULPI_REG_OTG_CTRL         6'h0A
`define ULPI_REG_OTG_CTRL_SET     6'h0B
`define ULPI_REG_OTG_CTRL_CLR     6'h0C
`define ULPI_REG_USB_INT_STATUS   6'h13
`define ULPI_REG_SCRATCH          6'h16
`define ULPI_REG_SCRATCH_SET      6'h17
`define ULPI_REG_SCRATCH_CLR      6'h18
`endif

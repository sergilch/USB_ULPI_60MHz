//=============================================================================
// usb_defs.vh -- USB 2.0 / Audio Class 1.0 constants
//=============================================================================
`ifndef USB_DEFS_VH
`define USB_DEFS_VH
`define USB_PID_OUT    4'h1
`define USB_PID_IN     4'h9
`define USB_PID_SOF    4'h5
`define USB_PID_SETUP  4'hD
`define USB_PID_DATA0  4'h3
`define USB_PID_DATA1  4'hB
`define USB_PID_ACK    4'h2
`define USB_PID_NAK    4'hA
`define USB_PID_STALL  4'hE

`define USB_REQ_GET_STATUS     8'h00
`define USB_REQ_CLEAR_FEATURE  8'h01
`define USB_REQ_SET_FEATURE    8'h03
`define USB_REQ_SET_ADDRESS    8'h05
`define USB_REQ_GET_DESCRIPTOR 8'h06
`define USB_REQ_GET_CONFIG     8'h08
`define USB_REQ_SET_CONFIG     8'h09
`define USB_REQ_GET_INTERFACE  8'h0A
`define USB_REQ_SET_INTERFACE  8'h0B

`define USB_DT_DEVICE     8'h01
`define USB_DT_CONFIG     8'h02
`define USB_DT_STRING     8'h03
`define USB_DT_DEVQUAL    8'h06
`endif

// Verilog-AMS file list (+define+USB_AMS).  Add the include directories
//   -incdir ../model -incdir ../tb
// and your simulator's AMS switches (e.g. Xcelium: xrun -ams, Questa ADMS, VCS-AMS).
// The same file list works for the digital core files; the three
// .va files are Verilog-A, .vams is Verilog-AMS, .v wrappers become mixed-signal
// because of the USB_AMS branch.
+define+USB_AMS
../ams/usb_fs_driver.va
../ams/usb_fs_receiver.va
../ams/usb_pullup.va
../ams/usb_pulldown.va
../ams/usb_cable.va
../ams/usb_vbus_src.va
../ams/usb_fs_afe.vams
../model/usb3320_phy_core.v
../model/uac_dev_core.v
../top/usb3320_phy.v
../top/uac_device.v
../tb/ulpi_tb_template.v
../tb/tb_uac_enum.v

//=============================================================================
// usb_crc.vh -- USB CRC functions.  `include INSIDE a module body.
//   usb_crc5       : 11-bit token field {endp[3:0], addr[6:0]} -> 5-bit field,
//                    already bit-reversed: place as-is in byte2[7:3].
//   usb_crc16_byte : running CRC-16 (init 16'hFFFF); final CRC = ~value,
//                    transmitted low byte first.
// Algorithms verified (Python) against: crc5(addr0,ep0)=02, crc5(addr1,ep0)=1D,
// crc16(80 06 00 01 00 00 40 00)=DD 94.
//=============================================================================
function [4:0] usb_crc5(input [10:0] d);
  integer i; reg [4:0] c; reg fb;
  begin
    c = 5'h1F;
    for (i = 0; i < 11; i = i + 1) begin
      fb = c[4] ^ d[i];
      c  = {c[3:0], 1'b0};
      if (fb) c = c ^ 5'h05;
    end
    c = ~c;
    usb_crc5 = {c[0], c[1], c[2], c[3], c[4]};
  end
endfunction

function [15:0] usb_crc16_byte(input [15:0] c, input [7:0] d);
  integer i; reg [15:0] r;
  begin
    r = c;
    for (i = 0; i < 8; i = i + 1) begin
      if (r[0] ^ d[i]) r = (r >> 1) ^ 16'hA001;
      else             r =  r >> 1;
    end
    usb_crc16_byte = r;
  end
endfunction

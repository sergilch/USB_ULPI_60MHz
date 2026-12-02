//-----------------------------------------------------------------------------
// aio_glue.v - shared-resource glue of the all-in-one FPGA design
//
// aio_uart_sel  one UART (PmodUSBUART on the ZedBoard JA header) for the four
//               block controllers.  SW1:SW0 select the block: 00 TX ('T'),
//               01 RX ('R'), 10 PLL ('P'), 11 CDR ('C'); register 00h of
//               every block returns its letter, so a host can check where it
//               is talking.  The selection follows the switches only after
//               they have been stable AND both UART lines have been idle for
//               2^SETTLE_W clk cycles (2^16 at 60 MHz = 1.1 ms, about 100 byte
//               times at 921600 baud): flipping a switch during a transfer or
//               an RX dump never cuts a byte.  The unselected controllers see
//               an idle line (1).
//               Select over the UART (FW-1): 53h A5h 30h+k ('S', magic, '0'..'3')
//               selects block k at once (middle of the last stop bit), so a host
//               may send R 00h right behind it and check the ID.  53h A5h 2Dh
//               ('-') gives the selection back to the switches.  The override
//               also ends when the (settled) switches change.  The bytes count
//               only at a frame boundary (cmd_idle of the selected controller at
//               every start bit), so 53h as register data or an address does
//               nothing; during an RX dump they are ignored.  The controllers
//               ignore all of them in state 0.
//               Command timeout (FW-3): after 2^TO_W clk cycles (2^20 = 17.5 ms)
//               without a low level on uart_rxd, cmd_rst returns the command
//               state machines of all four controllers to state 0: a frame cut
//               by an unplugged adapter never joins up with the next one.  A
//               resync byte would not do: every value is legal register data.
//               A host must not pause longer than that inside a frame.
//
// aio_spi_arb   the merged board has one SPI_SCK / SPI_SDI pair for the TX DAC,
//               the RX DAC, the PLL DAC / ADC and the CDR DAC / ADC (separate
//               CS#, separate ADC DOUT).  Each block's SPI engine starts a
//               frame only while its spi_gnt is high (tx_ctrl, rx_ctrl,
//               pll_ctrl, cdr_ctrl input spi_gnt; tied to 1 on the single
//               boards).  A token goes round the four engines: the owner gets
//               gnt for one cycle (ph = 0); if it starts, its act (internal
//               or pin-level CS# low) holds the token until the frame ends,
//               otherwise the token moves on after a second cycle.  An engine
//               starting at the edge after its gnt cycle shows act one cycle
//               later, before the token can move, so two frames never
//               overlap.  The token comes round within 8 cycles of a free
//               bus; the longest frame (ADC, 15 x 40 cycles) delays another
//               engine by 10 us, far below the DAC / ADC update rates.
//               SCK = OR of the engines' SCK (all idle low); SDI = the SDI of
//               the engine whose CS# is low at its pins.
//-----------------------------------------------------------------------------
`timescale 1ns/1ps

module aio_uart_sel #(
    parameter integer SETTLE_W = 16,
    parameter integer TO_W     = 20,
    parameter integer CLK_HZ   = 60000000,
    parameter integer BAUD     = 921600
) (
    input  wire       clk,
    input  wire       rst_n,
    input  wire [1:0] sw,
    input  wire       uart_rxd,       // from the host
    output reg        uart_txd,       // to the host
    output reg  [1:0] sel,
    output wire [3:0] rxd_k,          // to the block controllers
    input  wire [3:0] txd_k,          // from the block controllers
    input  wire [3:0] cmd_idle,       // controller k is between two frames
    output reg        cmd_rst         // command timeout, to all controllers
);
    localparam integer DIV = CLK_HZ / BAUD;

    // ---------------- byte receiver (as in the controllers) ----------------
    reg [2:0]  u_s;
    reg [15:0] u_cnt;
    reg [3:0]  u_bit;
    reg [7:0]  u_sh, u_byte;
    reg        u_busy, u_vld, u_fb;       // u_fb: the byte started at a frame boundary
    always @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            u_s <= 3'b111; u_cnt <= 0; u_bit <= 0; u_sh <= 0; u_busy <= 0;
            u_vld <= 0; u_byte <= 0; u_fb <= 0;
        end else begin
            u_s   <= {u_s[1:0], uart_rxd};
            u_vld <= 1'b0;
            if (!u_busy) begin
                if (u_s[2:1] == 2'b10) begin
                    u_busy <= 1'b1; u_cnt <= DIV / 2; u_bit <= 0; u_fb <= cmd_idle[sel];
                end
            end else if (u_cnt != 0) begin
                u_cnt <= u_cnt - 1;
            end else begin
                u_cnt <= DIV - 1;
                if (u_bit == 0) begin
                    if (u_s[2]) u_busy <= 1'b0;
                    u_bit <= 1;
                end else if (u_bit <= 8) begin
                    u_sh  <= {u_s[2], u_sh[7:1]};
                    u_bit <= u_bit + 1;
                end else begin
                    u_busy <= 1'b0;
                    if (u_s[2]) begin u_vld <= 1'b1; u_byte <= u_sh; end
                end
            end
        end
    end

    // ---------------- command timeout ----------------
    reg [TO_W-1:0] to_cnt;
    always @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            to_cnt <= 0; cmd_rst <= 1'b0;
        end else if (!u_s[1]) begin
            to_cnt <= 0; cmd_rst <= 1'b0;
        end else if (&to_cnt) begin
            cmd_rst <= 1'b1;
        end else begin
            to_cnt <= to_cnt + 1'b1;
        end
    end

    // ---------------- select sequence 53h A5h 30h+k / 2Dh ----------------
    reg [1:0] ss;
    always @(posedge clk or negedge rst_n) begin
        if (!rst_n)       ss <= 2'd0;
        else if (cmd_rst) ss <= 2'd0;
        else if (u_vld)
            ss <= !u_fb                              ? 2'd0 :
                  (u_byte == 8'h53)                  ? 2'd1 :
                  (ss == 2'd1 && u_byte == 8'hA5)    ? 2'd2 : 2'd0;
    end
    wire s_last = u_vld && u_fb && ss == 2'd2;
    wire s_set  = s_last && u_byte[7:2] == 6'b001100;    // '0'..'3'
    wire s_rel  = s_last && u_byte == 8'h2D;             // '-'

    // ---------------- selection ----------------
    reg       ovr;                        // selected over the UART
    reg [1:0] sw_l;                       // last settled switch position
    reg       sw_ok;                      // sw_l valid
    reg [1:0]          sw_s1, sw_s2, sw_q;
    reg [1:0]          rx_s;
    reg [SETTLE_W-1:0] cnt;
    always @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            sw_s1 <= 2'd0; sw_s2 <= 2'd0; sw_q <= 2'd0; rx_s <= 2'b11; cnt <= 0; sel <= 2'd0;
            uart_txd <= 1'b1; ovr <= 1'b0; sw_l <= 2'd0; sw_ok <= 1'b0;
        end else begin
            sw_s1 <= sw; sw_s2 <= sw_s1;
            rx_s  <= {rx_s[0], uart_rxd};
            uart_txd <= txd_k[sel];
            if (sw_s2 != sw_q || !rx_s[1] || !txd_k[sel]) begin
                sw_q <= sw_s2; cnt <= 0;              // switch moved or a byte on a line
            end else if (&cnt) begin
                sw_l <= sw_q; sw_ok <= 1'b1;
                if (!ovr || (sw_ok && sw_q != sw_l)) begin sel <= sw_q; ovr <= 1'b0; end
            end else begin
                cnt <= cnt + 1'b1;
            end
            if (s_set) begin sel <= u_byte[1:0]; ovr <= 1'b1; end
            if (s_rel) ovr <= 1'b0;
        end
    end
    assign rxd_k = {sel == 2'd3 ? uart_rxd : 1'b1, sel == 2'd2 ? uart_rxd : 1'b1,
                    sel == 2'd1 ? uart_rxd : 1'b1, sel == 2'd0 ? uart_rxd : 1'b1};
endmodule

module aio_spi_arb (
    input  wire       clk,
    input  wire       rst_n,
    input  wire [3:0] act,            // engine k busy (internal or pin-level CS# low)
    input  wire [3:0] cs_pin,         // engine k has a CS# low at its pins
    input  wire [3:0] sck,
    input  wire [3:0] sdi,
    output wire [3:0] gnt,
    output wire       spi_sck,
    output wire       spi_sdi
);
    reg [1:0] own;
    reg       ph;
    wire      busy = act[own];
    always @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            own <= 2'd0; ph <= 1'b0;
        end else if (busy) begin
            ph <= 1'b0;                               // frame running: keep the token
        end else if (!ph) begin
            ph <= 1'b1;                               // grant cycle over: wait for act
        end else begin
            own <= own + 2'd1; ph <= 1'b0;
        end
    end
    assign gnt     = (!ph && !busy) ? (4'b0001 << own) : 4'b0000;
    assign spi_sck = |sck;
    assign spi_sdi = |(sdi & cs_pin);
endmodule

//-----------------------------------------------------------------------------
// usb_ulpi_pad_ring.v - ULPI / RESETB pad cells of the PHY (X-FAB xh018 BBSUD8F)
//
// The 13 digital I/O cells (bidirectional, 8 mA, Schmitt-trigger input, gated
// pull-up / pull-down), their protection pulls and the NAND tree, without any
// logic of the PHY.  Used by usb_phy_ulpi_chip (chip top, around
// usb_phy_ulpi_digital) and by usb_ulpi_phy_pads (register-level test top,
// around usb_ulpi_phy_top).  Moved here unchanged from usb_ulpi_phy_pads
// (WORK_PLAN 8.1).
//
//   chip pins            BBSUD8F cells               core side
//   PAD_ULPI_CLK   <---- out  A = clkout              CLKOUT (usb_clk_gen)
//   PAD_ULPI_DATA  <---> bidir A = data_out,          ulpi_data_*
//                        EN = !data_oe, Y = data_in
//   PAD_ULPI_DIR   <---- out                          ulpi_dir
//   PAD_ULPI_NXT   <---- out                          ulpi_nxt
//   PAD_ULPI_STP   ----> in   Y = stp                 ulpi_stp
//   PAD_RESETB     ----> in   Y = resetb              to the reset synchronizer
//
// BBSUD8F pin use (behaviour as in the library model, X-FAB/BBSUD8F.v)
//   EN is active low: EN = 0 drives PAD with A.  Input-only cells have EN = 1, A = 0;
//   output-only cells have EN = 0 and Y unused.
//   Pulls: PUEN = 0 pull-up; PUEN = 1, PDEN = 0 pull-down; PUEN = PDEN = 1 none.
//
// ULPI interface protection (ULPI 1.1 section 3.12, Interface Control bit 7 "Interface
// Protect Disable", reset 0 = protection on; protect_dis = ifc_ctrl[7])
//   * STP has a weak pull-up while the protection is on, so a Link that tri-states its
//     outputs is seen as STP = 1.
//   * DATA[7:0] have weak pull-downs while the protection is on and the PHY is not
//     driving the bus (ulpi_data_oe = 0), so a floating bus reads 00h.
//   Writing Interface Control bit 7 = 1 switches both off.  DIR, NXT, CLK and RESETB
//   have no pulls.  The holding state that goes with the STP pull-up (ignore DATA and
//   keep DIR low while STP is unexpectedly high) is in usb_ulpi_core.
//   Compared with the USB3320 (datasheet DS00001792, Digital IO table and section on
//   the Link start-up): its STP pull-up is switched the same way; its DATA pull-downs
//   are on in ULPI synchronous mode regardless of the protect bit.  Here they follow
//   the protect bit and are off while the PHY drives DATA, which ULPI 1.1 also allows
//   (the pull-downs are optional, and the protect bit may switch them off) and saves
//   current.  RESETB has no pull, like the USB3320 (the Link must drive it).
//   Open: the BBSUD8F pull polarity is taken from the simulation model only (work
//   plan D8), and the USB3320 tri-states its ULPI outputs while RESETB is low, whereas
//   here DIR / NXT / CLK stay driven during reset (work plan D9).
//
// NAND tree (DFT): the PI / PO pins of all 13 cells form one chain, PI of the first
//   cell tied to 1, in the order STP, RESETB, DATA0..DATA7, DIR, NXT, CLK; the end of
//   the chain is nand_tree_out.  Putting the output cells into input mode for the test
//   belongs to the DFT controller (work plan Phase 7) and is not done here.
//
// Supplies: the cells' VDDI / VDDOI / VDDRI and GNDI / GNDOI / GNDRI / PSUB pins are
//   tied to supply1 / supply0 nets; in the layout they come from the pad ring.
//-----------------------------------------------------------------------------
`timescale 1ns/1ps

module usb_ulpi_pad_ring (
    // chip pins
    inout  wire        PAD_ULPI_CLK,
    inout  wire [7:0]  PAD_ULPI_DATA,
    inout  wire        PAD_ULPI_DIR,
    inout  wire        PAD_ULPI_NXT,
    inout  wire        PAD_ULPI_STP,
    inout  wire        PAD_RESETB,
    // core side
    input  wire        clkout,
    input  wire [7:0]  ulpi_data_out,
    input  wire        ulpi_data_oe,
    output wire [7:0]  ulpi_data_in,
    input  wire        ulpi_dir,
    input  wire        ulpi_nxt,
    output wire        ulpi_stp,
    output wire        resetb,
    input  wire        protect_dis,    // Interface Control bit 7
    // DFT
    output wire        nand_tree_out
);

    // ---------------- supplies of the I/O cells ----------------
    supply1 vdd;
    supply0 gnd;

    wire protect_en = ~protect_dis;                     // Interface Protect Disable = 0
    wire stp_puen   = ~protect_en;                      // 0 = pull-up on
    wire data_pden  = ~(protect_en & ~ulpi_data_oe);    // 0 = pull-down on (PUEN = 1)

    // NAND-tree chain: nt[0] = 1, nt[k+1] = PO of cell k
    wire [13:0] nt;
    assign nt[0]         = 1'b1;
    assign nand_tree_out = nt[13];

    // ---------------- inputs ----------------
    BBSUD8F u_pad_stp (
        .A(1'b0), .EN(1'b1), .PUEN(stp_puen), .PDEN(1'b1),
        .PAD(PAD_ULPI_STP), .Y(ulpi_stp), .PI(nt[0]), .PO(nt[1]),
        .VDDI(vdd), .VDDOI(vdd), .VDDRI(vdd), .GNDI(gnd), .GNDOI(gnd), .GNDRI(gnd), .PSUB(gnd)
    );

    BBSUD8F u_pad_resetb (
        .A(1'b0), .EN(1'b1), .PUEN(1'b1), .PDEN(1'b1),
        .PAD(PAD_RESETB), .Y(resetb), .PI(nt[1]), .PO(nt[2]),
        .VDDI(vdd), .VDDOI(vdd), .VDDRI(vdd), .GNDI(gnd), .GNDOI(gnd), .GNDRI(gnd), .PSUB(gnd)
    );

    // ---------------- bidirectional data ----------------
    genvar i;
    generate
        for (i = 0; i < 8; i = i + 1) begin : g_data
            BBSUD8F u_pad_data (
                .A(ulpi_data_out[i]), .EN(~ulpi_data_oe), .PUEN(1'b1), .PDEN(data_pden),
                .PAD(PAD_ULPI_DATA[i]), .Y(ulpi_data_in[i]), .PI(nt[2+i]), .PO(nt[3+i]),
                .VDDI(vdd), .VDDOI(vdd), .VDDRI(vdd), .GNDI(gnd), .GNDOI(gnd), .GNDRI(gnd), .PSUB(gnd)
            );
        end
    endgenerate

    // ---------------- outputs ----------------
    wire dir_y, nxt_y, clk_y;                              // read-back, unused

    BBSUD8F u_pad_dir (
        .A(ulpi_dir), .EN(1'b0), .PUEN(1'b1), .PDEN(1'b1),
        .PAD(PAD_ULPI_DIR), .Y(dir_y), .PI(nt[10]), .PO(nt[11]),
        .VDDI(vdd), .VDDOI(vdd), .VDDRI(vdd), .GNDI(gnd), .GNDOI(gnd), .GNDRI(gnd), .PSUB(gnd)
    );

    BBSUD8F u_pad_nxt (
        .A(ulpi_nxt), .EN(1'b0), .PUEN(1'b1), .PDEN(1'b1),
        .PAD(PAD_ULPI_NXT), .Y(nxt_y), .PI(nt[11]), .PO(nt[12]),
        .VDDI(vdd), .VDDOI(vdd), .VDDRI(vdd), .GNDI(gnd), .GNDOI(gnd), .GNDRI(gnd), .PSUB(gnd)
    );

    BBSUD8F u_pad_clk (
        .A(clkout), .EN(1'b0), .PUEN(1'b1), .PDEN(1'b1),
        .PAD(PAD_ULPI_CLK), .Y(clk_y), .PI(nt[12]), .PO(nt[13]),
        .VDDI(vdd), .VDDOI(vdd), .VDDRI(vdd), .GNDI(gnd), .GNDOI(gnd), .GNDRI(gnd), .PSUB(gnd)
    );

endmodule

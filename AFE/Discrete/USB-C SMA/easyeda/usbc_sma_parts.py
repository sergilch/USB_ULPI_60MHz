"""usbc_sma_parts.py - parts and connectivity of the USB-C plug -> SMA breakout
(imported by gen_schematic.py; keep in sync with ../README.md)

PARTS[ref] = dict(sheet, sym (LCSC of the symbol), value, mpn, lcsc, mfr, note)
NETS[ref]  = {pin: net}; pins are symbol pin numbers, or pin names (resolved
             by gen_schematic.py against the cached symbol; a name must be
             unique in the symbol).

Passive fixture: a USB-C plug (all 24 contacts) that plugs into the receptacle
of the device under test (DUT), every high-speed pair to edge-launch SMAs, the
low-speed pins to 2-pin headers.  No AC-coupling capacitors: USB 3.x puts them
at the transmitter, on the DUT.

Net names are the DUT receptacle's signal names.  Plug contact Ax mates
receptacle Ax when the plug is inserted one way, receptacle Bx when flipped;
so SSTX1 is the DUT's TX1 only in the first orientation (flipped: its TX2).
"""

PARTS = {}
DNP = set()
S1 = "1_USB_C_SMA"
TITLES = {S1: "USB-C plug (24 contacts) -> 12 x SMA, low-speed pins to headers"}
GROUPS = {S1: []}
NETS = {}


def ic(ref, sheet, sym, mpn, lcsc, mfr, value=None, note=""):
    PARTS[ref] = dict(sheet=sheet, sym=sym, value=value or mpn, mpn=mpn, lcsc=lcsc, mfr=mfr, note=note)
    return ref


def con(ref, **pins):
    NETS.setdefault(ref, {}).update({k.lstrip("_"): v for k, v in pins.items()})


def group(sheet, caption, refs):
    GROUPS[sheet].append((caption, list(refs)))


RES = {  # value -> (symbol / LCSC, MPN), UNI-ROYAL
    "0": ("C17168", "0402WGF0000TCE"),          # 0402: smallest pad step on the 45 ohm line
    "5.1k": ("C23186", "0603WAF5101T5E"),
    "56k": ("C23206", "0603WAF5602T5E"),
}
_nr = [0]


def r(sheet, val, a, b, note="", dnp=False):
    _nr[0] += 1
    ref = "R%d" % _nr[0]
    sym, mpn = RES[val]
    PARTS[ref] = dict(sheet=sheet, sym=sym, value=val + ("R" if val[-1].isdigit() else ""), mpn=mpn, lcsc=sym,
                      mfr="UNI-ROYAL", note=note)
    NETS[ref] = {"1": a, "2": b}
    if dnp:
        DNP.add(ref)
    return ref


def sma(ref, net, note=""):
    """edge-launch SMA jack: pin 1 centre, 2-5 body (GND)"""
    ic(ref, S1, "C54815025", "HL3-SMA-KHD0.76", "C54815025", "HenryTech", "SMA " + net.replace("_SMA", ""),
       note=note or "edge launch, 50 ohm, DC-18 GHz; bottom legs on the 0.8 mm spacer")
    con(ref, _1=net, _2="GND", _3="GND", _4="GND", _5="GND")
    return ref


def hdr(ref, net, note):
    ic(ref, S1, "C124375", "Header 1x2 2.54mm", "C124375", "Ckmtw", note=note)
    con(ref, _1=net, _2="GND")
    return ref


# ---------------------------------------------------------------------------
# J1: the plug.  Contacts by symbol pin number (the symbol's names: SSTXp1 ...).
ic("J1", S1, "C2928940", "MC-336", "C2928940", "SOFNG", "USB-C plug 24P",
   note="male, straddle mount: clamps a 0.7-0.8 mm board edge, rows A top / B bottom")
con("J1",
    A1="GND", A12="GND", B1="GND", B12="GND", _25="GND",       # 25: shell
    A2="SSTX1_P", A3="SSTX1_N", B11="SSRX1_P", B10="SSRX1_N",
    B2="SSTX2_P", B3="SSTX2_N", A11="SSRX2_P", A10="SSRX2_N",
    A6="DP1", A7="DN1", B6="DP2", B7="DN2",
    A4="VBUS", A9="VBUS", B4="VBUS", B9="VBUS",
    A5="CC1", B5="CC2", A8="SBU1", B8="SBU2")
group(S1, "J1  USB-C plug, all 24 contacts (names: DUT receptacle, plug not flipped)", ["J1"])

# SuperSpeed: straight to the SMAs, 50 ohm per line (85-90 ohm differential), matched within each pair
group(S1, "SuperSpeed lanes 1 / 2 -> SMA (direct, 50 ohm, P/N length-matched)",
      [sma("J2", "SSTX1_P"), sma("J3", "SSTX1_N"), sma("J4", "SSRX1_P"), sma("J5", "SSRX1_N"),
       sma("J6", "SSTX2_P"), sma("J7", "SSTX2_N"), sma("J8", "SSRX2_P"), sma("J9", "SSRX2_N")])

# USB 2.0: both D+/D- contact pairs.  A receptacle normally ties A6-B6 and A7-B7
# (the AFE boards' J102 does), so both pairs connected would put two 50 ohm loads
# on each wire: the B pair is linked by DNP 0 ohm, the A pair by fitted 0 ohm
# (same pads on both, so both paths are equal).
g = [r(S1, "0", "DP1", "DP1_SMA", "D+ pair A6: fitted"), r(S1, "0", "DN1", "DN1_SMA", "D- pair A7: fitted"),
     r(S1, "0", "DP2", "DP2_SMA", "D+ pair B6: DNP (receptacle ties A6-B6)", dnp=True),
     r(S1, "0", "DN2", "DN2_SMA", "D- pair B7: DNP (receptacle ties A7-B7)", dnp=True)]
g += [sma("J10", "DP1_SMA"), sma("J11", "DN1_SMA"), sma("J12", "DP2_SMA"), sma("J13", "DN2_SMA")]
group(S1, "USB 2.0 D+/D- (A6/A7, B6/B7) -> SMA via 0 ohm links (B pair DNP)", g)

# low-speed: VBUS, CC, SBU to headers; optional CC terminations (all DNP)
g = [hdr("J14", "VBUS", "VBUS / GND (A4 A9 B4 B9); nothing on the fixture loads VBUS"),
     hdr("J15", "CC1", "CC1 / GND"), hdr("J16", "CC2", "CC2 (VCONN in a cable plug) / GND"),
     hdr("J17", "SBU1", "SBU1 / GND"), hdr("J18", "SBU2", "SBU2 / GND"),
     r(S1, "5.1k", "CC1", "GND", "Rd: the fixture acts as a sink, a source switches VBUS on", dnp=True),
     r(S1, "56k", "VBUS", "CC1", "Rp (legacy, default USB power): the fixture acts as a source", dnp=True)]
group(S1, "VBUS, CC, SBU -> headers; CC terminations (DNP, fit at most one)", g)

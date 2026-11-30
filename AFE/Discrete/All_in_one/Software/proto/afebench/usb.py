"""afebench.usb - USB 2.0 packet helpers (T2 packet editor, X7 expected packets, emulator)

Byte streams exactly as the FPGA sequencers build them:
  tx_seq.v      pattern 0 Test_Packet (56-byte ROM), 1 user buffer, 5 PRBS7 packet
  cdr_txgen.v   HS packets: SYNC, DATA0, TXLEN PRBS7 bytes (seed 5Ah)
and the line coding: NRZI (J = 1, a 0 toggles), bit stuffing after six 1s,
HS SYNC 32 bits / FS-LS 8 bits, HS EOP = 8 bits without stuffing (01111111 NRZI-
encoded: a toggle followed by seven non-toggles).
"""

PIDS = {"OUT": 0xE1, "IN": 0x69, "SOF": 0xA5, "SETUP": 0x2D, "DATA0": 0xC3, "DATA1": 0x4B,
        "DATA2": 0x87, "MDATA": 0x0F, "ACK": 0xD2, "NAK": 0x5A, "STALL": 0x1E, "NYET": 0x96,
        "PRE": 0x3C, "SPLIT": 0x78, "PING": 0xB4}
PID_NAMES = {v: k for k, v in PIDS.items()}
PID_NAMES[0x3C] = "PRE/ERR"

TEST_PACKET = bytes([0xC3] + [0x00] * 9 + [0xAA] * 8 + [0xEE] * 8 + [0xFE] + [0xFF] * 11 +
                    [0x7F, 0xBF, 0xDF, 0xEF, 0xF7, 0xFB, 0xFD, 0xFC, 0x7E, 0xBF, 0xDF, 0xEF,
                     0xF7, 0xFB, 0xFD, 0x7E, 0xB6, 0xCE])          # tx_seq.v ROM, CRC included


def crc16(data):
    """USB CRC16 over data (value to send: low byte first)"""
    c = 0xFFFF
    for b in data:
        c ^= b
        for _ in range(8):
            c = (c >> 1) ^ 0xA001 if c & 1 else c >> 1
    return c ^ 0xFFFF


def crc5(value11):
    """USB CRC5 of an 11-bit token field (address + endpoint, or frame number)"""
    c = 0x1F
    for i in range(11):
        b = (value11 >> i) & 1
        fb = (c ^ b) & 1
        c >>= 1
        if fb:
            c ^= 0x14
    return c ^ 0x1F


def crc5_ok(b1, b2):
    v = b1 | (b2 << 8)
    return crc5(v & 0x7FF) == (v >> 11)


# ---------------------------------------------------------------- builders (T2)
def token(pid, addr=0, endp=0):
    """OUT / IN / SETUP / PING token: PID, ADDR (7), ENDP (4), CRC5"""
    v = (addr & 0x7F) | ((endp & 0xF) << 7)
    v |= crc5(v) << 11
    return bytes([PIDS[pid] if isinstance(pid, str) else pid, v & 0xFF, v >> 8])


def sof(frame):
    v = frame & 0x7FF
    v |= crc5(v) << 11
    return bytes([PIDS["SOF"], v & 0xFF, v >> 8])


def data(pid, payload):
    c = crc16(payload)
    return bytes([PIDS[pid] if isinstance(pid, str) else pid]) + bytes(payload) + bytes([c & 0xFF, c >> 8])


def handshake(pid):
    return bytes([PIDS[pid]])


TEMPLATES = {
    "SOF": lambda: sof(0x123),
    "IN": lambda: token("IN", 1, 1),
    "OUT": lambda: token("OUT", 1, 2),
    "SETUP": lambda: token("SETUP", 0, 0),
    "SETUP_DATA0": lambda: data("DATA0", bytes([0x80, 0x06, 0x00, 0x01, 0x00, 0x00, 0x40, 0x00])),
    "ACK": lambda: handshake("ACK"),
    "NAK": lambda: handshake("NAK"),
    "STALL": lambda: handshake("STALL"),
}


def check(pkt):
    """the rx_decode.py verdict of one packet: 'CRC16 ok', 'CRC5 error', ..."""
    if not pkt:
        return "empty"
    pid = pkt[0]
    if (pid & 0x0F) != (~pid >> 4) & 0x0F:
        return "PID error"
    name = PID_NAMES.get(pid, "?")
    if name in ("DATA0", "DATA1", "DATA2", "MDATA"):
        if len(pkt) < 3:
            return "short"
        return "CRC16 ok" if crc16(pkt[1:-2]) == pkt[-2] | (pkt[-1] << 8) else "CRC16 error"
    if name in ("OUT", "IN", "SOF", "SETUP", "SPLIT", "PING"):
        return "CRC5 ok" if len(pkt) == 3 and crc5_ok(pkt[1], pkt[2]) else "CRC5 error"
    return "ok" if len(pkt) == 1 else "length error"


# ---------------------------------------------------------------- PRBS7
def prbs7_tx(n, state=0x7F):
    """tx_seq.v prbs7_byte: output bit = x[6], shift in x[6]^x[5]"""
    out = bytearray()
    x = state
    for _ in range(n):
        o = 0
        for i in range(8):
            o |= ((x >> 6) & 1) << i
            x = ((x << 1) & 0x7F) | (((x >> 6) ^ (x >> 5)) & 1)
        out.append(o)
    return bytes(out)


def prbs7_packet(length):
    """tx_seq.v pattern 5: DATA0, length PRBS7 bytes, CRC16"""
    return data("DATA0", prbs7_tx(length))


def tx_packet(pattern, length=0, user=b""):
    """packet body (no SYNC) of tx_seq.v for patterns 0, 1, 5; None for the line patterns"""
    if pattern in (0, 6, 7):
        return TEST_PACKET
    if pattern == 1:
        n = 1 if length == 0 else min(64, length)
        return bytes(user[:n]).ljust(n, b"\0")
    if pattern == 5:
        return prbs7_packet(length)
    return None


# ---------------------------------------------------------------- line coding
def line_bits(pkt, hs=True, sync=True):
    """packet bytes -> line levels (J = 1) from SYNC to the end of the EOP, idle J before"""
    bits = []
    if sync:
        bits += [0] * (31 if hs else 7) + [1]
    ones = 0
    stuffed = []
    for b in bits:
        stuffed.append(b)
    for byte in pkt:
        for i in range(8):
            b = (byte >> i) & 1
            stuffed.append(b)
            if b:
                ones += 1
                if ones == 6:
                    stuffed.append(0)
                    ones = 0
            else:
                ones = 0
    level = 1                                        # idle J
    out = []
    for b in stuffed:
        if b == 0:
            level ^= 1
        out.append(level)
    if hs:
        eop = [0] + [1] * 7                          # NRZI data of the HS EOP, no stuffing
        for b in eop:
            if b == 0:
                level ^= 1
            out.append(level)
    return out

"""afebench.rxdecode - RX capture decoder (X5), comparison (X7), digital eye (X12)

Port of ../../Receiver/host/rx_decode.py (same algorithm and numbers; the tests
check parity with that script on the same captures).  Capture word =
{dc, sq, s, m}, each byte 8 samples, bit 0 oldest:
  m, s   RX_OUT through the master / slave ISERDESE2 at 960 MS/s; interleaved
         s0 m0 s1 m1 ... (slave first when tap_s >= tap_m) = 4 samples per HS bit
  sq, dc SQUELCH_A, DISC_A at 960 MS/s
"""
from . import usb

SAMPLE_NS = 1e3 / 1920.0
SQ_NS = 1e3 / 960.0
P_NOM = 4.0
TAP_PS = 78.125


def load(path):
    words, meta = [], {}
    with open(path) as f:
        for ln in f:
            ln = ln.strip()
            if not ln:
                continue
            if ln.startswith("#"):
                for kv in ln[1:].split():
                    if "=" in kv:
                        k, v = kv.split("=", 1)
                        meta[k] = v
                continue
            words.append(int(ln, 16))
    return words, meta


def save(path, words, meta):
    with open(path, "w") as f:
        f.write("# " + " ".join("%s=%s" % kv for kv in meta.items()) + "\n")
        f.write("\n".join("%08X" % x for x in words) + "\n")


def streams(words, slave_first=True):
    x, sq, dc = [], [], []
    for w in words:
        m, s = w & 0xFF, (w >> 8) & 0xFF
        for i in range(8):
            a, b = (s >> i) & 1, (m >> i) & 1
            x += [a, b] if slave_first else [b, a]
            sq.append((w >> (16 + i)) & 1)
            dc.append((w >> (24 + i)) & 1)
    return x, sq, dc


def recover(x, idle_bits=12, centres=None):
    """bursts of activity -> list of (first_edge, last_edge, line bits);
    centres (list) collects (edge position - bit centre) / period for the digital eye"""
    edges = [k for k in range(1, len(x)) if x[k] != x[k - 1]]
    bursts, i = [], 0
    while i < len(edges):
        j = i
        while j + 1 < len(edges) and edges[j + 1] - edges[j] < idle_bits * P_NOM:
            j += 1
        grp = edges[i:j + 1]
        if len(grp) >= 8:
            bits, p = [], P_NOM
            t = grp[0] - 0.5 + p / 2
            bits.append(x[min(int(round(t)), len(x) - 1)])
            ei = 1
            tend = grp[-1] + 8 * p
            while t + p < min(tend, len(x) - 1):
                tn = t + p
                while ei < len(grp) and grp[ei] - 0.5 <= tn:
                    e = grp[ei] - 0.5
                    if e > t:
                        err = e - (t + p / 2)
                        if centres is not None:
                            centres.append(err / p)  # 0 = edge exactly half a period after the centre
                        tn += err / 4
                        p += err / 64
                    ei += 1
                t = tn
                bits.append(x[min(int(round(t)), len(x) - 1)])
            bursts.append((grp[0], grp[-1], bits))
        i = j + 1
    return bursts


def decode_line(bits):
    d = [1 if bits[i] == bits[i - 1] else 0 for i in range(1, len(bits))]
    k, zeros = 0, 0
    while k < len(d) and not (d[k] == 1 and zeros >= 6):
        zeros = zeros + 1 if d[k] == 0 else 0
        k += 1
    if k >= len(d):
        return None, "no SYNC"
    out, run, i = [], 0, k + 1
    eop = False
    while i < len(d):
        b = d[i]
        if run == 6:
            if b == 1:
                eop = True
                break
            run = 0
            i += 1
            continue
        out.append(b)
        run = run + 1 if b else 0
        i += 1
    if not eop:
        return None, "no EOP"
    out = out[:-7] if len(out) >= 7 else []
    nb = len(out) // 8
    data = [sum(out[8 * j + i] << i for i in range(8)) for j in range(nb)]
    return data, "ok" if len(out) % 8 == 0 else "%d extra bits" % (len(out) % 8)


def analyse(words, meta):
    """packet table: t_ns, bits, pid, bytes (hex list), status, t_on_ns, t_off_ns, disc_ns"""
    tap_m, tap_s = int(meta.get("tap_m", 0)), int(meta.get("tap_s", 7))
    x, sq, dc = streams(words, slave_first=tap_s >= tap_m)
    res = []
    for e0, e1, bits in recover(x):
        data, st = decode_line(bits)
        t0, t1 = e0 * SAMPLE_NS, (e1 + 8 * P_NOM) * SAMPLE_NS
        j0 = int(t0 / SQ_NS)
        f = next((j for j in range(max(j0 - 48, 1), min(len(sq), j0 + 200))
                  if sq[j - 1] == 1 and sq[j] == 0), None)
        j1 = int(t1 / SQ_NS)
        r = next((j for j in range(j1, len(sq)) if sq[j - 1] == 0 and sq[j] == 1), None)
        dch = [j for j in range(max(j0, 1), min(len(dc), j1 + 100)) if dc[j - 1] == 0 and dc[j] == 1]
        res.append(dict(t_ns=round(t0, 2), bits=len(bits),
                        pid=usb.PID_NAMES.get(data[0], "?") if data else None,
                        bytes=["%02X" % b for b in data] if data else None,
                        status=st if data is None else usb.check(data) + ("" if st == "ok" else ", " + st),
                        t_on_ns=round(f * SQ_NS - t0, 2) if f is not None else None,
                        t_off_ns=round(r * SQ_NS - t1, 2) if r is not None else None,
                        disc_ns=[round(j * SQ_NS - t0, 2) for j in dch]))
    return res


# ---------------------------------------------------------------- FS / LS (Y6)
FSLS_SPB = {"FS": 1920.0 / 12.0, "LS": 1920.0 / 1.5}       # samples per bit of the interleaved stream


def decode_fsls_bits(bits):
    """line levels from the first K of SYNC to the last data bit (EOP removed) ->
    (bytes, status): NRZI, SYNC KJKJKJKK, unstuffing; the end is the end of the bits"""
    d = [1 if bits[i] == bits[i - 1] else 0 for i in range(1, len(bits))]
    k, zeros = 0, 0
    while k < len(d) and not (d[k] == 1 and zeros >= 6):
        zeros = zeros + 1 if d[k] == 0 else 0
        k += 1
    if k >= len(d):
        return None, "no SYNC"
    out, run = [], 0
    for b in d[k + 1:]:
        if run == 6:
            if b == 1:
                return None, "stuffing error"
            run = 0
            continue
        out.append(b)
        run = run + 1 if b else 0
    nb = len(out) // 8
    data = [sum(out[8 * j + i] << i for i in range(8)) for j in range(nb)]
    return data, "ok" if len(out) % 8 == 0 else "%d extra bits" % (len(out) % 8)


def analyse_fsls(words, meta, speed="FS", idle_bits=8):
    """FS / LS packets: run lengths between RX_OUT edges / samples per bit -> line bits.
    The EOP's SE0 reads as K on RX_OUT (assumption until S3): the last K run is two bits
    shorter.  Same table as analyse(); t_on / t_off are not defined at FS."""
    spb = FSLS_SPB[speed]
    tap_m, tap_s = int(meta.get("tap_m", 0)), int(meta.get("tap_s", 7))
    x, _, _ = streams(words, slave_first=tap_s >= tap_m)
    edges = [k for k in range(1, len(x)) if x[k] != x[k - 1]]
    res, i = [], 0
    while i < len(edges):
        j = i
        while j + 1 < len(edges) and edges[j + 1] - edges[j] < idle_bits * spb:
            j += 1
        grp = edges[i:j + 1]
        i = j + 1
        if len(grp) < 4 or x[grp[0]] != 0 or x[grp[-1]] != 1:
            continue                                   # a burst runs J -> K ... -> J
        bits = [1]
        runs = []
        for a, b in zip(grp, grp[1:]):
            runs.append([x[a], max(1, int(round((b - a) / spb)))])
        nb = sum(n for _, n in runs)
        if runs and runs[-1][0] == 0:
            runs[-1][1] -= 2                           # the SE0 of the EOP
        for lvl, n in runs:
            bits += [lvl] * max(0, n)
        data, st = decode_fsls_bits(bits)
        if data is None and (grp[0] < idle_bits * spb or len(x) - grp[-1] < idle_bits * spb):
            continue                                   # cut off at the buffer start / end
        rate = nb / ((grp[-1] - grp[0]) * SAMPLE_NS * 1e-3) if nb else None
        res.append(dict(t_ns=round(grp[0] * SAMPLE_NS, 2), bits=len(bits) - 1,
                        pid=usb.PID_NAMES.get(data[0], "?") if data else None,
                        bytes=["%02X" % b for b in data] if data else None,
                        status=st if data is None else usb.check(data) + ("" if st == "ok" else ", " + st),
                        t_on_ns=None, t_off_ns=None, disc_ns=[],
                        rate_mbps=round(rate, 4) if rate else None))
    return res


def good(r):
    return bool(r["bytes"]) and r["status"].split(",")[0].endswith("ok")


# ---------------------------------------------------------------- X7
def compare(res, expected):
    """expected: list of packets (bytes).  Per decoded packet: match / bit errors.
    Returns dict(found, expected, in_order, packets=[...], bit_errors)"""
    exp = [bytes(e) for e in expected]
    rows, k, bit_err = [], 0, 0
    for r in res:
        got = bytes(int(b, 16) for b in r["bytes"]) if r["bytes"] else b""
        ref = exp[k % len(exp)] if exp else b""
        n = max(len(got), len(ref))
        diff = [i for i in range(n) if (got[i:i + 1] or b"\x100") != (ref[i:i + 1] or b"\x100")]
        bits = sum(bin((got[i] if i < len(got) else 0) ^ (ref[i] if i < len(ref) else 0)).count("1") for i in diff)
        ok = not diff
        rows.append(dict(t_ns=r["t_ns"], status=r["status"], match=ok, bytes_wrong=diff[:16], bit_errors=bits))
        bit_err += bits
        if ok:
            k += 1
    found_in_order = 0
    for r in res:
        if found_in_order < len(exp) and r["bytes"] and bytes(int(b, 16) for b in r["bytes"]) == exp[found_in_order] \
                and good(r):
            found_in_order += 1
    return dict(found=sum(1 for x in rows if x["match"]), decoded=len(rows), expected=len(exp),
                in_order=found_in_order == len(exp), packets=rows, bit_errors=bit_err)


# ---------------------------------------------------------------- interleave (X-1 tap optimisation)
def interleave(words, meta):
    """skew of the slave behind the master from the edge statistics: in s0 m0 s1 m1
    an edge at an odd index fell between s_i and m_i, so with edges spread over the
    grid the odd fraction = (slave delay - master delay) / 1.04 ns; ideal 0.5.
    Needs edges that slide over the grid (rate offset or jitter)."""
    tap_m, tap_s = int(meta.get("tap_m", 0)), int(meta.get("tap_s", 7))
    x, _, _ = streams(words, slave_first=tap_s >= tap_m)
    odd = even = 0
    for k in range(1, len(x)):
        if x[k] != x[k - 1]:
            if k & 1:
                odd += 1
            else:
                even += 1
    n = odd + even
    frac = odd / n if n else None
    skew = frac * 2 * SAMPLE_NS * 1e3 if n else None
    best = None
    if n:
        fixed = skew - abs(tap_s - tap_m) * TAP_PS            # path skew without the taps
        best = abs(tap_m + (SAMPLE_NS * 1e3 - fixed) / TAP_PS)
    return dict(edges=n, odd_fraction=round(frac, 4) if n else None,
                skew_ps=round(skew, 1) if n else None, tap_s_estimate=round(best, 2) if best is not None else None)


# ---------------------------------------------------------------- X12
def digital_eye(words, meta, bins=32):
    """RX_OUT edge positions against the recovered bit clock: histogram over one UI
    (bin 0 = -0.5 UI ... bins-1 = +0.5 UI around the ideal edge), peak-to-peak and
    RMS jitter in ps.  The sample grid (0.52 ns = 1/4 UI) quantises the result."""
    tap_m, tap_s = int(meta.get("tap_m", 0)), int(meta.get("tap_s", 7))
    x, _, _ = streams(words, slave_first=tap_s >= tap_m)
    dev = []
    recover(x, centres=dev)                          # deviation of each edge from its expected place, UI
    hist = [0] * bins
    for u in dev:
        hist[max(0, min(bins - 1, int((u + 0.5) * bins)))] += 1
    ui_ps = 1e6 / 480.0
    if not dev:
        return dict(edges=0, hist=hist, pp_ps=None, rms_ps=None, mean_ui=None, ui_ps=ui_ps)
    mean = sum(dev) / len(dev)
    rms = (sum((d - mean) ** 2 for d in dev) / len(dev)) ** 0.5
    return dict(edges=len(dev), hist=hist, pp_ps=round((max(dev) - min(dev)) * ui_ps, 1),
                rms_ps=round(rms * ui_ps, 1), mean_ui=round(mean, 4), ui_ps=ui_ps)

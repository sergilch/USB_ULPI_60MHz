#!/usr/bin/env python3
"""check_regmap.py - check aio_regmap.yaml against the real block controllers

    python3 check_regmap.py                # all blocks
    python3 check_regmap.py CDR PLL        # some blocks
    python3 check_regmap.py -v             # print every transaction

For each block the script generates an Icarus Verilog testbench around the
controller (tx_ctrl / rx_ctrl / pll_ctrl / cdr_ctrl, file and module from the
YAML), drives it over its UART (BAUD = CLK_HZ / 16 to keep the simulation short)
and compares with the YAML:

  1. after reset, every address (TX: 00h..1Fh, the 4-bit decode aliases;
     others: 00h..3Fh, 7Fh, 80h, FFh): rw -> reset value, ro -> const or the
     value given by `rtl` (every controller input is driven with a fixed
     signature value), wo and unmapped -> 00h;
  2. every byte of every rw register is written FFh, 00h and its reset value and
     read back (writable bits, zero_reads_as); every wo register is written once;
  3. activity per write on the watched outputs (`triggers`, pulse-field
     `action`s): a trigger must fire on every write (commit "high": only on the
     highest byte), an action only when its bit is written 1, nothing else;
  4. RX: the dump command (`D`) against a memory model of the capture buffer,
     including the address wrap, and DUMP_CRC after each dump;
  5. all rw registers written back to reset, then step 1 again.

Prints REGMAP CHECK PASSED / REGMAP CHECK FAILED; exit code 0 / 1.
Needs iverilog / vvp.  Work files in ../build/regmap/.
"""
import argparse
import binascii
import hashlib
import os
import re
import struct
import subprocess
import sys

import regmap_lib

HERE = os.path.dirname(os.path.abspath(__file__))
BUILD = os.path.join(HERE, "..", "build", "regmap")
CLK_HZ = 60000000
DIV = 16
SETTLE = 4000            # clk cycles after a write (DAC / ADC / ADF4002 frames)
RESET_WAIT = 20000
FIXED_INPUTS = {"spi_gnt": 1, "adc_sdo": 0, "cmd_rst": 0}


# ---------------------------------------------------------------- RTL parsing
def parse_module(path, module):
    with open(path) as f:
        src = f.read()
    src_nc = re.sub(r"//[^\n]*", "", src)
    i = src_nc.index("module " + module)
    j = src_nc.index(");", i)
    hdr = src_nc[i:j]
    params = {}
    for m in re.finditer(r"parameter\s+(?:\[[^\]]*\]\s*)?(\w+)\s*=\s*([^,\)\n]+)", hdr):
        params[m.group(1)] = vlit(m.group(2).strip())
    ports = []
    for line in hdr.split("\n"):
        m = re.match(r"\s*(input|output)\s+(?:wire|reg)?\s*(\[[^\]]+\])?\s*([A-Za-z_]\w*)", line)
        if m:
            ports.append((m.group(1), m.group(2), m.group(3)))
    return params, ports


def vlit(s):
    m = re.fullmatch(r"(?:\d+)?'([dhb])([0-9a-fA-F_]+)", s)
    if m:
        return int(m.group(2).replace("_", ""), {"d": 10, "h": 16, "b": 2}[m.group(1)])
    return int(s)


def width_of(rng, params):
    if rng is None:
        return 1
    msb, lsb = rng[1:-1].split(":")
    ev = lambda e: int(eval(re.sub(r"[A-Za-z_]\w*", lambda m: str(params[m.group(0)]), e), {}))
    return ev(msb) - ev(lsb) + 1


def signature(name, width):
    v = int.from_bytes(hashlib.sha256(name.encode()).digest()[:8], "little") & ((1 << width) - 1)
    if width > 1 and v in (0, (1 << width) - 1):
        v ^= 0x5
    return v


# ---------------------------------------------------------------- expectations
def ro_expect(reg, inputs, port_widths):
    """(value, care mask) of an ro register"""
    if reg.const is not None:
        return int(reg.const), (1 << reg.width) - 1
    val, care, pos = 0, 0, reg.width
    for kind, n, port, msb, lsb in reg.rtl_parts(port_widths):
        pos -= n
        if kind == "zero":
            care |= ((1 << n) - 1) << pos
        elif kind == "x":
            pass
        else:
            sig = inputs[port]
            if kind == "g2b":
                part = regmap_lib.g2b(sig, port_widths[port])
            elif msb is not None:
                part = sig >> lsb
            else:
                part = sig
            val |= (part & ((1 << n) - 1)) << pos
            care |= ((1 << n) - 1) << pos
    if pos != 0:
        raise regmap_lib.RegMapError("%s: rtl parts give %d bits, width %d" % (reg.where, reg.width - pos, reg.width))
    return val, care


def byte_of(v, k):
    return (v >> (8 * k)) & 0xFF


# ---------------------------------------------------------------- testbench
class Probe:
    def __init__(self, block, rtl_dir):
        self.b = block
        rtl = block.rtl
        self.rtl_path = os.path.normpath(os.path.join(rtl_dir, rtl["file"]))
        self.module = rtl["module"]
        self.clk = rtl["clk"]
        params, ports = parse_module(self.rtl_path, self.module)
        params.update(rtl.get("params") or {})
        params.update({"CLK_HZ": CLK_HZ, "BAUD": CLK_HZ // DIV})
        self.params = params
        self.ports = [(d, n, width_of(r, params)) for d, r, n in ports]
        self.port_widths = {n: w for d, n, w in self.ports}
        names = {n for _, n, _ in self.ports}
        for req in (self.clk, "rst_n", "uart_rxd", "uart_txd"):
            if req not in names:
                raise SystemExit("%s: port %s missing" % (self.module, req))
        self.mem = "raddr" in names and "rdata" in names
        self.inputs = {}
        for d, n, w in self.ports:
            if d != "input" or n in (self.clk, "rst_n", "uart_rxd", "rdata"):
                continue
            self.inputs[n] = FIXED_INPUTS.get(n, signature(n, w))
        watch = []
        for r in block.registers:
            for t in r.triggers + r.triggers_cond:
                watch.append(t)
            for f in r.actions:
                if f.action:
                    watch.append(f.action)
        self.watch = list(dict.fromkeys(watch))
        for w in self.watch:
            base = w.split("[")[0]
            if base not in names:
                raise SystemExit("%s: watched signal %s is not a port" % (self.module, w))
        self.ops = []          # (kind, args, expectation)

    # ---- op list ----
    def read(self, addr, exp=None, care=0xFF, what=""):
        self.ops.append(("R", (addr,), (exp, care, what)))

    def write(self, addr, data, act=None, what=""):
        self.ops.append(("W", (addr, data), (act, what)))

    def dump(self, off, n, exp_words):
        self.ops.append(("D", (off, n), exp_words))

    def expected_byte(self, addr, state):
        r, k = self.b.at(addr)
        if r is None:
            return 0, 0xFF, "unmapped"
        if r.access == "rw":
            return byte_of(r.readback(state[r.name]), k), 0xFF, "%s[%d]" % (r.name, k)
        if r.access == "wo":
            return 0, 0xFF, "%s (wo)" % r.name
        v, c = ro_expect(r, self.inputs, self.port_widths)
        return byte_of(v, k), byte_of(c, k), "%s[%d]" % (r.name, k)

    def read_all(self, state, tag):
        b = self.b
        if b.addr_bits == 4:
            addrs = list(range(0x20))
        else:
            addrs = list(range(0x40)) + [0x7F, 0x80, 0xFF]
        for a in addrs:
            e, c, what = self.expected_byte(a, state)
            self.read(a, e, c, "%s %s" % (tag, what))

    def build_ops(self):
        b = self.b
        state = {r.name: r.reset for r in b.registers if r.access == "rw"}
        self.read_all(state, "reset")
        for r in b.registers:
            if r.access == "rw":
                cur = r.reset
                for k in range(r.nbytes):
                    for val in (0xFF, 0x00, byte_of(r.reset, k)):
                        cur = (cur & ~(0xFF << 8 * k)) | (val << 8 * k)
                        self.write(r.addr + k, val, self.activity(r, k, val),
                                   "%s[%d] <- %02Xh" % (r.name, k, val))
                        state[r.name] = cur
                        exp = r.readback(cur)
                        for kk in range(r.nbytes):
                            self.read(r.addr + kk, byte_of(exp, kk), 0xFF,
                                      "%s[%d] after %s[%d] <- %02Xh" % (r.name, kk, r.name, k, val))
            elif r.access == "wo":
                for k in range(r.nbytes):
                    self.write(r.addr + k, 0xA5, self.activity(r, k, 0xA5), "%s[%d] <- A5h" % (r.name, k))
                    self.read(r.addr + k, 0, 0xFF, "%s[%d] (wo) reads 0" % (r.name, k))
        for r in b.registers:          # back to reset (wo side effects, e.g. BUF_ADDR)
            if r.access == "rw":
                for k in range(r.nbytes):
                    self.write(r.addr + k, byte_of(r.reset, k), None, "restore %s[%d]" % (r.name, k))
        if self.mem:
            aw = self.b.capture["aw"]
            pre = b.reg("PRE").reset
            ta = self.inputs["trig_addr"]
            for off, n in ((5, 6), ((1 << aw) - 3, 6)):
                words = [memword((ta - pre + off + i) % (1 << aw)) for i in range(n)]
                self.dump(off, n, words)
                crc = binascii.crc_hqx(struct.pack("<HH%dI" % n, off, n, *words), 0xFFFF)
                for k in range(2):
                    self.read(b.reg("DUMP_CRC").addr + k, byte_of(crc, k), 0xFF, "DUMP_CRC[%d] after the dump" % k)
            self.read(0x00, b.id, 0xFF, "ID after the dumps")
        self.read_all(state, "final")

    def activity(self, r, k, val):
        """{watched signal: True (must fire) / False (must not) / None (don't care)}"""
        exp = {}
        for w in self.watch:
            if w in r.triggers_cond:
                exp[w] = None
            elif w in r.triggers:
                exp[w] = (r.commit != "high") or (k == r.nbytes - 1)
            else:
                exp[w] = False
            for f in r.actions:
                if f.action == w:
                    lo, hi = 8 * k, 8 * k + 7
                    if f.lsb >= lo and f.msb <= hi:
                        exp[w] = bool((val << lo) & f.mask)
        return exp

    # ---- testbench text ----
    def tb(self):
        L = []
        w = L.append
        w("`timescale 1ns/1ps")
        w("module tb_regmap_probe;")
        w("    localparam DIV = %d;" % DIV)
        w("    reg %s = 1'b0;" % self.clk)
        w("    always #8 %s = ~%s;" % (self.clk, self.clk))
        w("    reg rst_n = 1'b0;")
        w("    reg uart_rxd = 1'b1;")
        conns = []
        for d, n, wd in self.ports:
            rng = "" if wd == 1 else "[%d:0] " % (wd - 1)
            if n in (self.clk, "rst_n", "uart_rxd"):
                pass
            elif d == "input" and n == "rdata":
                w("    reg  %s%s;" % (rng, n))
            elif d == "input":
                w("    wire %s%s = %d'h%X;" % (rng, n, wd, self.inputs[n]))
            else:
                w("    wire %s%s;" % (rng, n))
            conns.append(".%s(%s)" % (n, n))
        if self.mem:
            w("    always @(posedge %s) rdata <= raddr * 32'h9E3779B1;   // capture-buffer model" % self.clk)
        pp = ", ".join(".%s(%d)" % (k, v) for k, v in sorted(self.params.items()) if k in self.module_params())
        w("    %s #(%s) dut (%s);" % (self.module, pp, ", ".join(conns)))
        for i, s in enumerate(self.watch):
            w("    integer act%d = 0;  always @(%s) act%d = act%d + 1;   // %s" % (i, s, i, i, s))
        w("    reg [7:0] rxq [0:4095];")
        w("    integer rxn = 0;")
        w("    initial begin : urx")
        w("        integer i; reg [7:0] b;")
        w("        forever begin")
        w("            @(negedge uart_txd);")
        w("            repeat (DIV / 2) @(posedge %s);" % self.clk)
        w("            for (i = 0; i < 8; i = i + 1) begin repeat (DIV) @(posedge %s); b[i] = uart_txd; end" % self.clk)
        w("            repeat (DIV) @(posedge %s);" % self.clk)
        w("            rxq[rxn] = b; rxn = rxn + 1;")
        w("        end")
        w("    end")
        w("    task send(input [7:0] b);")
        w("        integer i;")
        w("        begin")
        w("            uart_rxd = 1'b0; repeat (DIV) @(posedge %s);" % self.clk)
        w("            for (i = 0; i < 8; i = i + 1) begin uart_rxd = b[i]; repeat (DIV) @(posedge %s); end" % self.clk)
        w("            uart_rxd = 1'b1; repeat (DIV) @(posedge %s);" % self.clk)
        w("        end")
        w("    endtask")
        w("    task op_r(input [7:0] a);")
        w("        integer n0, t;")
        w("        begin")
        w("            n0 = rxn; send(8'h52); send(a);")
        w("            t = 0; while (rxn == n0 && t < 40 * DIV) begin @(posedge %s); t = t + 1; end" % self.clk)
        w("            if (rxn == n0) $display(\"R %02X --\", a); else $display(\"R %02X %02X\", a, rxq[n0]);")
        w("            repeat (2 * DIV) @(posedge %s);" % self.clk)
        w("        end")
        w("    endtask")
        w("    task op_w(input [7:0] a, input [7:0] d);")
        w("        begin")
        w("            %s" % " ".join("act%d = 0;" % i for i in range(len(self.watch))))
        w("            send(8'h57); send(a); send(d);")
        w("            repeat (%d) @(posedge %s);" % (SETTLE, self.clk))
        acts = "".join(" %0d" for _ in self.watch)
        args = "".join(", act%d" % i for i in range(len(self.watch)))
        w("            $display(\"W %%02X %%02X%s\", a, d%s);" % (acts, args))
        w("        end")
        w("    endtask")
        if self.mem:
            w("    task op_d(input [15:0] off, input [15:0] n);")
            w("        integer n0, t, i;")
            w("        begin")
            w("            n0 = rxn; send(8'h44); send(off[7:0]); send(off[15:8]); send(n[7:0]); send(n[15:8]);")
            w("            t = 0; while (rxn < n0 + 4 * n && t < (4 * n + 4) * 12 * DIV) begin @(posedge %s); t = t + 1; end" % self.clk)
            w("            $write(\"D %0d %0d\", off, n);")
            w("            for (i = 0; i < n; i = i + 1)")
            w("                if (n0 + 4 * i + 3 < rxn) $write(\" %02X%02X%02X%02X\", rxq[n0+4*i+3], rxq[n0+4*i+2], rxq[n0+4*i+1], rxq[n0+4*i]);")
            w("                else $write(\" --\");")
            w("            $write(\"\\n\");")
            w("            repeat (4 * DIV) @(posedge %s);" % self.clk)
            w("        end")
            w("    endtask")
        w("    initial begin")
        w("        repeat (20) @(posedge %s); rst_n = 1'b1;" % self.clk)
        w("        repeat (%d) @(posedge %s);" % (RESET_WAIT, self.clk))
        for kind, args, _ in self.ops:
            if kind == "R":
                w("        op_r(8'h%02X);" % args)
            elif kind == "W":
                w("        op_w(8'h%02X, 8'h%02X);" % args)
            else:
                w("        op_d(16'd%d, 16'd%d);" % args)
        w("        $display(\"END\");")
        w("        $finish;")
        w("    end")
        w("endmodule")
        return "\n".join(L) + "\n"

    def module_params(self):
        params, _ = parse_module(self.rtl_path, self.module)
        return params

    # ---- run + compare ----
    def run(self, verbose=False):
        os.makedirs(BUILD, exist_ok=True)
        tbf = os.path.join(BUILD, "tb_regmap_%s.v" % self.b.name.lower())
        exe = os.path.join(BUILD, "regmap_%s.vvp" % self.b.name.lower())
        with open(tbf, "w") as f:
            f.write(self.tb())
        subprocess.run(["iverilog", "-g2005", "-o", exe, tbf, self.rtl_path], check=True)
        out = subprocess.run(["vvp", "-n", exe], check=True, capture_output=True, text=True).stdout
        lines = [l for l in out.splitlines() if l[:2] in ("R ", "W ", "D ") or l == "END"]
        errs = []
        if not lines or lines[-1] != "END":
            errs.append("simulation did not finish")
        res = lines[:-1] if lines and lines[-1] == "END" else lines
        if len(res) != len(self.ops):
            errs.append("%d results for %d operations" % (len(res), len(self.ops)))
        for (kind, args, exp), line in zip(self.ops, res):
            t = line.split()
            if kind == "R":
                e, care, what = exp
                if t[2] == "--":
                    errs.append("R %02Xh (%s): no reply" % (args[0], what))
                elif e is not None and (int(t[2], 16) ^ e) & care:
                    errs.append("R %02Xh (%s): read %s, expected %02Xh (mask %02Xh)" % (args[0], what, t[2], e, care))
                if verbose:
                    print("  %s   ; %s" % (line, what))
            elif kind == "W":
                act, what = exp
                counts = [int(x) for x in t[3:]]
                if act is not None:
                    for s, c in zip(self.watch, counts):
                        want = act.get(s)
                        if want is True and c == 0:
                            errs.append("W %s: no activity on %s" % (what, s))
                        elif want is False and c != 0:
                            errs.append("W %s: unexpected activity on %s (%d edges)" % (what, s, c))
                if verbose:
                    print("  %s   ; %s  [%s]" % (line, what, " ".join(self.watch)))
            else:
                got = [g.upper() for g in t[3:]]
                want = ["%08X" % x for x in exp]
                if got != want:
                    errs.append("D off %d n %d: got %s, expected %s" % (args[0], args[1], " ".join(got), " ".join(want)))
                if verbose:
                    print("  %s" % line)
        return errs


def memword(a):
    return (a * 0x9E3779B1) & 0xFFFFFFFF


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("blocks", nargs="*")
    ap.add_argument("--yaml", default=regmap_lib.DEFAULT_YAML)
    ap.add_argument("-v", "--verbose", action="store_true")
    a = ap.parse_args()
    rm = regmap_lib.load(a.yaml)
    names = a.blocks or list(rm.blocks)
    fail = 0
    for n in names:
        b = rm.blocks[n.upper()]
        p = Probe(b, os.path.dirname(os.path.abspath(a.yaml)))
        try:
            p.build_ops()            # port widths resolve the whole-port rtl parts here
        except regmap_lib.RegMapError as e:
            print("%-4s %s" % (b.name, e))
            fail += 1
            continue
        if a.verbose:
            print("%s (%s): %d operations, watching %s" % (b.name, p.module, len(p.ops), ", ".join(p.watch)))
        errs = p.run(a.verbose)
        nr = sum(1 for o in p.ops if o[0] == "R")
        nw = sum(1 for o in p.ops if o[0] == "W")
        nd = sum(1 for o in p.ops if o[0] == "D")
        print("%-4s %-9s %3d reads, %3d writes, %d dumps: %s" %
              (b.name, p.module, nr, nw, nd, "ok" if not errs else "%d mismatches" % len(errs)))
        for e in errs[:40]:
            print("     " + e)
        fail += bool(errs)
    print("REGMAP CHECK PASSED" if not fail else "REGMAP CHECK FAILED")
    return 1 if fail else 0


if __name__ == "__main__":
    sys.exit(main())

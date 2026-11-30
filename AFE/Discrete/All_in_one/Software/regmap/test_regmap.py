#!/usr/bin/env python3
"""test_regmap.py - tests of the S0 register-map tool chain (stdlib unittest)

    python3 -m unittest -v test_regmap        (in Software/regmap)

The RTL probe and the C++ compile are skipped without iverilog / g++.
"""
import copy
import os
import shutil
import subprocess
import sys
import tempfile
import unittest

import yaml

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(HERE, "..", "proto"))

import regmap_lib  # noqa: E402

SOFTWARE = os.path.normpath(os.path.join(HERE, ".."))
DISCRETE = os.path.normpath(os.path.join(SOFTWARE, "..", ".."))


def raw_yaml():
    with open(regmap_lib.DEFAULT_YAML) as f:
        return yaml.safe_load(f)


class Validate(unittest.TestCase):
    def test_yaml_is_valid(self):
        rm = regmap_lib.load()
        self.assertEqual(sorted(b.letter for b in rm.blocks.values()), ["C", "P", "R", "T"])
        self.assertEqual(rm.protocol["baud"], 921600)

    def broken(self, edit, msg):
        d = raw_yaml()
        edit(d)
        with self.assertRaisesRegex(regmap_lib.RegMapError, msg):
            regmap_lib.from_dict(d)

    @staticmethod
    def reg(d, block, name):
        return next(r for r in d["blocks"][block]["registers"] if r["name"] == name)

    def test_overlapping_registers(self):
        self.broken(lambda d: self.reg(d, "CDR", "TXGAP").update(addr=0x03), "also belongs to")

    def test_reset_outside_fields(self):
        self.broken(lambda d: self.reg(d, "CDR", "IDLY").update(reset=0x20), "outside the rw fields")

    def test_overlapping_fields(self):
        def e(d):
            self.reg(d, "TX", "CTRL")["fields"][1]["bits"] = "1:0"
        self.broken(e, "overlaps")

    def test_duplicate_enum_name(self):
        def e(d):
            self.reg(d, "PLL", "CTRL")["fields"][2]["enum"][3] = "SMA"
        self.broken(e, "enum names must be unique")

    def test_unquoted_comma_in_flow_mapping(self):
        # `doc: a, b` inside {...} splits into an extra key: must be an error, not lost text
        d = yaml.safe_load("{name: X, bits: '0', access: rw, doc: stored, no function}")
        self.assertIn("no function", d)
        self.broken(lambda dd: self.reg(dd, "TX", "CTRL")["fields"].__setitem__(6, d), "unknown keys")

    def test_multibyte_rw_needs_commit(self):
        self.broken(lambda d: self.reg(d, "RX", "PRE").pop("commit"), "needs 'commit'")

    def test_ro_rtl_width(self):
        self.broken(lambda d: self.reg(d, "PLL", "PHASE").update(rtl=["0:4", "x:5"]), "rtl parts give")

    def test_id_letter(self):
        self.broken(lambda d: d["blocks"]["TX"].update(id=0x55), "is not the letter")

    def test_beyond_decoded_address_bits(self):
        def e(d):
            r = copy.deepcopy(self.reg(d, "TX", "PKT_CNT"))
            r.update(name="EXTRA", addr=0x10)
            d["blocks"]["TX"]["registers"].append(r)
        self.broken(e, "decoded address bits")

    def test_semantics(self):
        rm = regmap_lib.load()
        cdr, pll, tx = rm.blocks["CDR"], rm.blocks["PLL"], rm.blocks["TX"]
        self.assertEqual(cdr.reg("CTRL").readback(0xFF), 0x7F)       # CLR is a pulse
        self.assertEqual(cdr.reg("TXLEN").readback(0), 1)             # zero_reads_as
        self.assertEqual(pll.reg("CTRL").readback(0xFF), 0x1F)        # LOL_CLR pulse, 7:6 unused
        self.assertEqual(tx.at(0x1D)[0].name, "TERM")                 # 4-bit decode alias
        self.assertEqual([regmap_lib.g2b(g, 3) for g in (0, 1, 3, 2, 6, 7, 5, 4)], list(range(8)))


class Generated(unittest.TestCase):
    def test_up_to_date(self):
        r = subprocess.run([sys.executable, os.path.join(HERE, "gen_regmap.py"), "--check"],
                           capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)

    def test_runtime_matches_library(self):
        from afebench import regmap as rt
        rm = regmap_lib.load()
        for b in rm.blocks.values():
            rb = rt.BLOCKS[b.name]
            self.assertIs(rt.block_by_letter(b.letter), rb)
            self.assertIs(rt.block_by_id(b.id), rb)
            for r in b.registers:
                q = rb.reg(r.name)
                self.assertEqual((q.addr, q.width, q.access, q.reset), (r.addr, r.width, r.access, r.reset))
                self.assertEqual(q.rw_mask, r.rw_mask)
                for v in (0, 0xFF, 0xA5A5, (1 << r.width) - 1):
                    self.assertEqual(q.readback(v), r.readback(v), (b.name, r.name, v))
                for a in range(r.addr, r.addr + r.nbytes):
                    self.assertEqual(rb.at(a)[0].name, r.name)

    def test_runtime_helpers(self):
        from afebench.regmap import BLOCKS
        ctrl = BLOCKS["CDR"].reg("CTRL")
        csrc = ctrl.field("CSRC")
        v = csrc.put(ctrl.reset, csrc.code("EXT"))
        self.assertEqual(v, 0x0C)
        self.assertEqual(ctrl.rmw_base(v | 0x80), 0x0C)               # CLR never written back
        self.assertEqual(csrc.label(2), "DAC_B")
        gap = BLOCKS["CDR"].reg("TXGAP").field("TXGAP")
        self.assertAlmostEqual(gap.to_unit(63), 4 * 64 * 1e3 / 60, places=3)
        self.assertEqual(gap.from_unit(gap.to_unit(17)), 17)

    @unittest.skipUnless(shutil.which("g++"), "no g++")
    def test_cpp_header(self):
        out = os.path.join(tempfile.mkdtemp(), "rst")
        src = os.path.join(SOFTWARE, "win", "afecore", "tests", "regmap_static_test.cpp")
        subprocess.run(["g++", "-std=c++20", "-Wall", "-Wextra", "-Werror", "-pedantic",
                        "-I" + os.path.join(SOFTWARE, "win", "afecore", "include"), src, "-o", out], check=True)
        r = subprocess.run([out], capture_output=True, text=True)
        self.assertIn("TEST PASSED", r.stdout)


@unittest.skipUnless(shutil.which("iverilog") and shutil.which("vvp"), "no Icarus Verilog")
class RtlProbe(unittest.TestCase):
    def run_check(self, yaml_path, *blocks):
        return subprocess.run([sys.executable, os.path.join(HERE, "check_regmap.py"), "--yaml", yaml_path]
                              + list(blocks), capture_output=True, text=True)

    def test_yaml_matches_rtl(self):
        r = self.run_check(regmap_lib.DEFAULT_YAML)
        self.assertIn("REGMAP CHECK PASSED", r.stdout, r.stdout)

    def test_mutations_are_caught(self):
        """each wrong statement in the YAML must make the probe fail"""
        with open(regmap_lib.DEFAULT_YAML) as f:
            text = f.read().replace("file: ../../../", "file: %s/" % DISCRETE)
        muts = {
            "PLL": ("        reset: 3150\n", "        reset: 3000\n"),                        # reset value
            "CDR": ("        reset: 2600\n        commit: high\n",
                    "        reset: 2600\n        commit: each\n"),                            # DAC commit
            "TX": ("        reset: 0x08\n        triggers: [dac_cs_n]\n", "        reset: 0x08\n"),  # missing trigger
            "RX": ('rtl: ["x:1", "status_in"]', 'rtl: ["status_in", "x:1"]'),             # ro source
        }
        muts_extra = [("PLL", ('rtl: ["ph_valid", "0:4", "phase"]', 'rtl: ["ph_valid", "0:3", "phase"]'))]
        tmp = tempfile.mkdtemp()
        for blk, (a, b) in list(muts.items()) + muts_extra:
            self.assertEqual(text.count(a), 1, blk)
            p = os.path.join(tmp, "mut_%s.yaml" % blk)
            with open(p, "w") as f:
                f.write(text.replace(a, b))
            r = self.run_check(p, blk)
            self.assertIn("REGMAP CHECK FAILED", r.stdout, "%s mutation not caught:\n%s" % (blk, r.stdout))


if __name__ == "__main__":
    unittest.main()

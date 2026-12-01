#!/usr/bin/env python3
"""gen_json.py - JSON copies of the shared YAML data for the C++ application (S4)

    python3 gen_json.py           limits/aio_limits.yaml -> json/aio_limits.json,
                                  procedures/*.yaml      -> json/procedures/*.json
    python3 gen_json.py --check   fail if a copy is missing or out of date

The YAML files stay the source (comments, hand editing); the C++ core reads the
JSON copies so it needs no YAML parser.  Both are committed; run_checks.sh checks
that they agree.
"""
import argparse
import glob
import json
import os
import sys

import yaml

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, "json")


def pairs():
    yield os.path.join(HERE, "limits", "aio_limits.yaml"), os.path.join(OUT, "aio_limits.json")
    for p in sorted(glob.glob(os.path.join(HERE, "procedures", "*.yaml"))):
        yield p, os.path.join(OUT, "procedures", os.path.basename(p)[:-5] + ".json")


def convert(src):
    with open(src, encoding="utf-8") as f:
        d = yaml.safe_load(f)
    d = {"generated_from": os.path.relpath(src, HERE).replace(os.sep, "/"), **d}
    return json.dumps(d, indent=1, ensure_ascii=False) + "\n"


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--check", action="store_true")
    a = ap.parse_args(argv)
    bad = 0
    for src, dst in pairs():
        text = convert(src)
        if a.check:
            old = open(dst, encoding="utf-8").read() if os.path.exists(dst) else None
            if old != text:
                print("%s: out of date (run shared/gen_json.py)" % os.path.relpath(dst, HERE))
                bad += 1
            continue
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        with open(dst, "w", encoding="utf-8") as f:
            f.write(text)
        print("wrote %s" % os.path.relpath(dst, HERE))
    if a.check:
        print("JSON COPIES %s" % ("OK" if not bad else "OUT OF DATE"))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())

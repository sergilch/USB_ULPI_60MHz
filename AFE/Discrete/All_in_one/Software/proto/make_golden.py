#!/usr/bin/env python3
"""make_golden.py - write the golden data of the C++ parity tests (shared/golden/)

    python3 make_golden.py            record every scenario of afebench.golden
    python3 make_golden.py --check    fail if a golden file differs from a fresh recording

Each file is a scenario (operations), the prototype's transcript against the emulator
and the result of every operation; see afebench/golden.py.  The C++ tests replay them
(win/tests/test_golden.cpp).  Re-record after a deliberate change of the prototype or
the emulator, and commit the files with that change.
"""
import argparse
import json
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from afebench import golden  # noqa: E402

OUT = os.path.join(HERE, "..", "shared", "golden")


def dumps(g):
    return json.dumps(g, indent=0, sort_keys=False) + "\n"


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--check", action="store_true")
    ap.add_argument("names", nargs="*", help="scenarios (default: all)")
    a = ap.parse_args(argv)
    os.makedirs(OUT, exist_ok=True)
    bad = 0
    every = dict(golden.SCENARIOS, **golden.SESSION_SCENARIOS, **golden.BENCH_SCENARIOS)
    for name in a.names or list(every):
        scen = every[name]
        rec = (golden.record_session if name in golden.SESSION_SCENARIOS else
               golden.record_bench if name in golden.BENCH_SCENARIOS else golden.record)
        g = rec(name, scen)
        res, want, done = golden.replay_check(json.loads(json.dumps(g)))
        if json.loads(json.dumps(res)) != json.loads(json.dumps(want)) or not done:
            print("%s: the prototype does not replay its own transcript" % name)
            bad += 1
            continue
        path = os.path.join(OUT, name + ".json")
        text = dumps(g)
        if a.check:
            old = open(path).read() if os.path.exists(path) else ""
            if old != text:
                print("%s: out of date (run make_golden.py)" % path)
                bad += 1
            continue
        with open(path, "w") as f:
            f.write(text)
        tr = g["transcript"]
        n = sum(len(t["events"]) for t in tr.values()) if "events" not in tr else len(tr["events"])
        print("%s: %d ops, %d events" % (os.path.relpath(path), len(g["ops"]), n))
    if a.check:
        print("GOLDEN %s" % ("OK" if not bad else "OUT OF DATE"))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())

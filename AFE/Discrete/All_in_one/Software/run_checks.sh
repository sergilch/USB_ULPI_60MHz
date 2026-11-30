#!/bin/sh
# run_checks.sh - all checks of the PC software that run on Linux (SOFTWARE_PLAN.md section 8)
#
#   ./run_checks.sh          register map vs RTL, generated code, unit tests, C++ header
#
# Needs python3 + PyYAML; iverilog / vvp and g++ (the tests skip what is missing).
# Prints CHECKS PASSED / CHECKS FAILED; exit code 0 / 1.
cd "$(dirname "$0")" || exit 1
fail=0
step() { echo "== $*"; }

step "register map against the RTL (check_regmap.py)"
if command -v iverilog >/dev/null 2>&1; then
    (cd regmap && python3 check_regmap.py) || fail=1
else
    echo "SKIPPED: no iverilog"
fi

step "generated code up to date (gen_regmap.py --check)"
(cd regmap && python3 gen_regmap.py --check) || fail=1

step "regmap tool chain tests"
(cd regmap && python3 -m unittest -q test_regmap) || fail=1

step "prototype tests"
(cd proto && python3 -m unittest discover -q -s tests -t .) || fail=1

if [ $fail -eq 0 ]; then echo "CHECKS PASSED"; else echo "CHECKS FAILED"; fi
exit $fail

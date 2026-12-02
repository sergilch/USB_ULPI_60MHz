#!/bin/sh
# run_checks.sh - all checks of the PC software that run on Linux (SOFTWARE_PLAN.md section 8)
#
#   ./run_checks.sh          register map vs RTL, generated code, unit tests, C++ header,
#                            JSON copies, golden data, C++ core + GoogleTest parity tests,
#                            UI: threaded worker tests + skin review against the reference
#                            shots (win/afeui/shots; afeui_shots --update to accept changes)
#   JOBS=n ./run_checks.sh   parallel C++ build jobs (default 2)
#
# Needs python3 + PyYAML (numpy for the scope tests, else skipped); iverilog / vvp, g++, cmake (the steps skip what is missing).
# The C++ tests need GoogleTest (system package, else CMake fetches it); the UI build
# fetches Dear ImGui, ImPlot, FreeType and stb (pinned, win/third_party).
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

step "JSON copies of limits / procedures up to date (shared/gen_json.py --check)"
python3 shared/gen_json.py --check || fail=1

step "golden data up to date (proto/make_golden.py --check)"
(cd proto && python3 make_golden.py --check) || fail=1

step "language files and help pages (shared/check_lang.py)"
if lang=$(python3 shared/check_lang.py); then echo "$lang" | tail -1; else echo "$lang"; fail=1; fi

step "program icon up to date (win/afeui/res/make_icon.py --check)"
python3 win/afeui/res/make_icon.py --check || fail=1

step "C++ core: build + GoogleTest (win/, build/win)"
built=0
if command -v cmake >/dev/null 2>&1; then
    { cmake -S win -B build/win >/dev/null &&
      cmake --build build/win -j "${JOBS:-2}" >/dev/null && built=1 &&
      build/win/tests/afecore_tests --gtest_brief=1; } || fail=1
else
    echo "SKIPPED: no cmake"
fi

step "UI: threaded board worker + reference shots (build/win/afeui)"
if [ $built -eq 1 ]; then
    build/win/afeui/afeui_tests --gtest_brief=1 || fail=1
    shots=$(build/win/afeui/afeui_shots --out build/shots --compare win/afeui/shots 2>&1) || fail=1
    echo "$shots" | tail -1
else
    echo "SKIPPED: no C++ build"
fi

if [ $fail -eq 0 ]; then echo "CHECKS PASSED"; else echo "CHECKS FAILED"; fi
exit $fail

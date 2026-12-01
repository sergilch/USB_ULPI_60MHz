# Procedure step lists

One YAML file per procedure, shared by the Python prototype (`proto/afebench/procedure.py`) and the C++ application. The schema is in the header of `procedure.py`. Each step may contain these keys, which are executed in this order:

- `confirm`: a manual action by the operator;
- `set`: register writes;
- `action`: a registered function, with its `args`;
- `expect`: a register field check;
- `measure`: manual readings, judged against `shared/limits/aio_limits.yaml`.

| File | Function | Source |
|---|---|---|
| `tx_bringup.yaml` | T9 | `Transmitter/doc/tx_board.md` §10, steps 3–9 |
| `rx_bringup.yaml` | X11 | `Receiver/doc/rx_board.md` §10, steps 2–8 (step 7: real link, not in the list) |
| `pll_bringup.yaml` | P10 | `PLL/doc/pll_board.md` §10 |
| `cdr_bringup.yaml` | D11 | `CDR/doc/cdr_board.md` §10, steps 1–7 |
| `board_bringup.yaml` | X-5 | all four, then X-1…X-4 |

The texts here are the English originals. Their translations are keys of `shared/lang/<code>.json`, made from the step ids: `proc.<procedure>.title`, `proc.<procedure>.<step>.title` / `.text` / `.confirm` and `proc.<procedure>.<step>.m.<limit key>` for a manual reading (S6). `shared/check_lang.py` lists the keys a changed text needs; it fails when a language lacks one.

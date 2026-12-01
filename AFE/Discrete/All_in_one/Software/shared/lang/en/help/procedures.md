# Procedures

A procedure is a list of steps that brings up one block or the whole board:

- **TX bring-up** (T9), **RX bring-up** (X11), **PLL bring-up** (P10), **CDR bring-up** (D11)
- **All-in-one board bring-up** (X-5): the four lists and the cross-block tests

Open one from the **Procedures** group or with the bring-up button of a block window.

## The runner

The left side lists the steps with their status; the right side shows the selected step: its text, the operator check, the action, the manual readings with their limits, the verdicts and notes.

- **Run remaining**: runs every step not yet run, in order.
- **Run from selected**: runs from the selected step to the end.
- **Repeat step**: runs the selected step again.
- **Skip step**: marks the step as skipped by the operator.
- **Pause**: stops after the current step; the run continues later with Run remaining.
- **New run** / **Open run...**: starts again, or continues a saved run.
- **Report**: the [HTML report](reports) of the run.

Manual steps ask for readings (a value with its unit, judged against the limit shown) or for a confirmation. Enter a value with either decimal separator; leave it empty to skip.

The run is saved after every step in `results/runs`, so it can be continued after a restart. Write remarks into **Operator note**; they appear in the report.

See also: [Reports](reports), [Contents](index).

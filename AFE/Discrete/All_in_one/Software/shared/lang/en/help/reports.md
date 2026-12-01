# Reports

Reports are HTML pages, one file each, readable in any browser and printable on A4 (the printout leaves out the folded data tables).

- **Result**: the **Report** button of a saved result.
- **Procedure run**: the **Report** button of the [runner](procedures). Summary, the step table with verdicts, readings and notes, then every result of the run.
- **Two-board report (Y9)**: written by the [cable tests](cable).

The report is written in the current [language](language) beside its JSON file as `<name>.<language>.html`, for example `board_bringup_AIO-7_20261201.ru.html`. Verdicts, titles and notes are translated; register names, derived-value names, data columns and the document references of the limits stay as they are.

From the command line, `afereport --lang ru file.json` writes the same report.

Plots are SVG drawings of the data; the full data table of each result is folded under **Data**.

See also: [Contents](index).

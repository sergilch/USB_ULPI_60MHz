// report.hpp - HTML reports (Q3, S6): one self-contained HTML page (inline CSS, SVG
// plots, no scripts) per document, printable to PDF from a browser (print CSS: A4,
// page breaks between steps / tests).
//
// Documents, as the core and the Python prototype write them (JSON):
//   - a procedure run (Run::to_dict(), <outdir>/runs/<pid>_<board>_<ts>.json, kind "afe_run")
//     -> per-board report: header, summary table, then every step with its text, the
//        verdicts against the limits, manual values, results (derived values, notes and an
//        SVG plot of the numeric columns), operator notes;
//   - the Y9 two-board report (cable::report(), kind "two-board report (Y9)") -> both
//     boards, the cable, every test in both directions (plots from the result files when
//     they are beside the report);
//   - one result (Result::to_dict()).
// Texts are in the given language: UI keys rep.* and the data texts by their English
// text (Lang::tx). Numbers in texts and tables use the language's decimal separator; the
// raw data table of a result (folded) stays invariant like the CSV.
//
//   afe::Lang ru = afe::Lang::load("ru");
//   std::string out = afe::report::write("runs/board_bringup_AIO-A_20261201_101500.json", "", ru);
#pragma once
#include <string>
#include <vector>

#include "afe/json.hpp"
#include "afe/lang.hpp"

namespace afe::report {

std::string run_html(const Json& run, const Lang& lang);
std::string two_board_html(const Json& rep, const Lang& lang, const std::string& base_dir = "");
std::string result_html(const Json& res, const Lang& lang);
// by the document's kind
std::string html(const Json& doc, const Lang& lang, const std::string& base_dir = "");
// reads json_path, writes the HTML (default: json_path with .<lang>.html); returns its path
std::string write(const std::string& json_path, const std::string& out_path, const Lang& lang);

// an SVG line plot of numeric columns: x column, y columns (at most 4 drawn)
std::string svg_plot(const std::vector<std::string>& columns, const Json& rows, std::size_t x, const std::vector<std::size_t>& ys,
                     const Lang& lang, int width = 640, int height = 280);

}  // namespace afe::report

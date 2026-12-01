// report.cpp - see report.hpp
#include "afe/report.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>

#include "afe/procedure.hpp"
#include "afe/results.hpp"

namespace afe::report {

namespace fs = std::filesystem;

namespace {

std::string esc(const std::string& s) {
    std::string o;
    o.reserve(s.size());
    for (char c : s) {
        switch (c) {
        case '&': o += "&amp;"; break;
        case '<': o += "&lt;"; break;
        case '>': o += "&gt;"; break;
        case '"': o += "&quot;"; break;
        default: o += c;
        }
    }
    return o;
}

std::string str(const Json& j, const char* key, const std::string& dflt = "") {
    const Json* v = j.is_object() ? j.find(key) : nullptr;
    if (!v || v->is_null()) return dflt;
    return v->is_string() ? v->as_string() : jsonable_text(*v);
}

const Json& arr(const Json& j, const char* key) {
    static const Json empty = Json::array();
    const Json* v = j.is_object() ? j.find(key) : nullptr;
    return v && v->is_array() ? *v : empty;
}

// a value for a table / text: numbers with the language's decimal separator
std::string val(const Json& v, const Lang& L) {
    if (v.is_null()) return "-";
    if (v.is_bool()) return L.tr(v.as_bool() ? "dlg.yes" : "dlg.no");
    if (v.is_int()) return std::to_string(v.as_int());
    if (v.is_number()) return L.fmt_g(v.as_double(), 6);
    if (v.is_string()) return v.as_string();
    return L.localize_numbers(jsonable_text(v));
}

std::string verdict_text(const std::string& v, const Lang& L) {
    // tr-keys: verdict.pass verdict.marginal verdict.fail verdict.info verdict.skipped verdict.none
    if (v.empty()) return L.tr("verdict.none");
    return L.has("verdict." + v) ? L.tr("verdict." + v) : v;
}

std::string badge(const std::string& v, const Lang& L) {
    std::string cls = v == FAIL ? "fail" : v == MARGINAL ? "marg" : v == PASS ? "pass" : v == SKIPPED ? "skip" : "info";
    return "<span class=\"v v-" + cls + "\">" + esc(verdict_text(v, L)) + "</span>";
}

const char* CSS = R"CSS(
body{font-family:"Noto Sans","Segoe UI",Arial,sans-serif;font-size:10.5pt;color:#111;margin:24px;max-width:1000px}
h1{font-size:17pt;margin:0 0 6px}h2{font-size:13pt;border-bottom:1px solid #888;margin:22px 0 8px;padding-bottom:2px}
h3{font-size:11.5pt;margin:14px 0 6px}h4{font-size:10.5pt;margin:10px 0 4px}
table{border-collapse:collapse;margin:4px 0 8px}th,td{border:1px solid #bbb;padding:2px 6px;text-align:left;vertical-align:top}
th{background:#eee}td.n{text-align:right;font-variant-numeric:tabular-nums}
table.meta td{border:none;padding:1px 12px 1px 0}table.meta td:first-child{color:#555}
.v{display:inline-block;padding:0 6px;border-radius:3px;font-weight:bold;white-space:nowrap}
.v-pass{background:#d6f0d6;color:#145214}.v-fail{background:#f6d2d2;color:#8a1010}.v-marg{background:#fbecc4;color:#6b4b00}
.v-info{background:#e2e8f0;color:#334}.v-skip{background:#eee;color:#666}
.step{page-break-inside:avoid;border-top:1px solid #ccc;padding-top:4px}.text{margin:4px 0;color:#222}
.note{color:#444;font-style:italic}.small{color:#666;font-size:9pt}svg{display:block;margin:4px 0 8px}
details{margin:4px 0}summary{cursor:pointer;color:#444}pre{font-size:9pt}
footer{margin-top:28px;border-top:1px solid #888;padding-top:4px;color:#666;font-size:9pt}
@media print{body{margin:0;max-width:none}.step,.test{page-break-inside:avoid}h2{page-break-after:avoid}details{display:none}}
@page{size:A4;margin:15mm}
)CSS";

std::string page(const std::string& title, const std::string& body, const Lang& L) {
    return "<!doctype html>\n<html lang=\"" + esc(L.code == "qps" ? std::string("en") : L.code) + "\">\n<head>\n<meta charset=\"utf-8\">\n<title>" +
           esc(title) + "</title>\n<style>" + CSS + "</style>\n</head>\n<body>\n" + body + "<footer>" +
           esc(L.tr("rep.footer", {now_iso(), L.name})) + "</footer>\n</body>\n</html>\n";
}

// ---------------------------------------------------------------- plot
double nice_step(double range, int n) {
    double raw = range / n, mag = std::pow(10.0, std::floor(std::log10(raw)));
    double f = raw / mag;
    return (f < 1.5 ? 1 : f < 3 ? 2 : f < 7 ? 5 : 10) * mag;
}

std::vector<double> ticks(double lo, double hi, int n) {
    std::vector<double> t;
    if (!(hi > lo)) return {lo};
    double st = nice_step(hi - lo, n);
    for (double v = std::ceil(lo / st) * st; v <= hi + st * 1e-9; v += st) t.push_back(std::abs(v) < st * 1e-9 ? 0.0 : v);
    return t;
}

std::string tick_text(double v, const Lang& L) {
    char b[32];
    std::snprintf(b, sizeof b, "%.4g", v);
    return L.localize_numbers(b);
}

// columns worth plotting: numeric in at least two rows
std::vector<std::size_t> numeric_columns(const Json& rows, std::size_t ncol) {
    std::vector<std::size_t> out;
    for (std::size_t c = 0; c < ncol; ++c) {
        int n = 0;
        for (const auto& r : rows.as_array())
            if (r.is_array() && c < r.size() && r[c].is_number() && !r[c].is_bool()) ++n;
        if (n >= 2) out.push_back(c);
    }
    return out;
}

std::string result_section(const Json& res, const Lang& L, int level, const std::string& file_dir, bool verdicts = true);

std::string verdict_table(const Json& vs, const Lang& L) {
    if (vs.size() == 0) return "";
    std::string h = "<table><tr><th>" + esc(L.tr("res.col_check")) + "</th><th>" + esc(L.tr("col.value")) + "</th><th>" +
                    esc(L.tr("res.col_limit")) + "</th><th>" + esc(L.tr("res.col_verdict")) + "</th><th>" + esc(L.tr("res.col_source")) +
                    "</th></tr>\n";
    for (const auto& v : vs.as_array()) {
        std::string label = str(v, "label", str(v, "key"));
        const Json* value = v.find("value");
        std::string unit = str(v, "unit");
        h += "<tr><td>" + esc(L.tx(label)) + "</td><td class=\"n\">" + esc((value ? val(*value, L) : "-") + (unit.empty() ? "" : " " + unit)) +
             "</td><td>" + esc(L.localize_numbers(str(v, "window"))) + "</td><td>" + badge(str(v, "verdict"), L) + "</td><td class=\"small\">" +
             esc(str(v, "src")) + "</td></tr>\n";
    }
    return h + "</table>\n";
}

std::string derived_table(const Json& d, const Lang& L) {
    if (!d.is_object() || d.size() == 0) return "";
    std::string h = "<table>";
    for (const auto& [k, v] : d.as_object()) h += "<tr><td>" + esc(k) + "</td><td class=\"n\">" + esc(val(v, L)) + "</td></tr>";
    return h + "</table>\n";
}

std::string notes_list(const Json& ns, const Lang& L) {
    if (ns.size() == 0) return "";
    std::string h = "<ul class=\"note\">";
    for (const auto& n : ns.as_array()) h += "<li>" + esc(L.tx(n.is_string() ? n.as_string() : jsonable_text(n))) + "</li>";
    return h + "</ul>\n";
}

std::string data_table(const Json& res) {
    const Json& cols = arr(res, "columns");
    const Json& rows = arr(res, "rows");
    if (cols.size() == 0 || rows.size() == 0) return "";
    std::string h = "<details><summary>" + std::to_string(rows.size()) + " x " + std::to_string(cols.size()) + "</summary><table><tr>";
    for (const auto& c : cols.as_array()) h += "<th>" + esc(c.is_string() ? c.as_string() : jsonable_text(c)) + "</th>";
    h += "</tr>\n";
    std::size_t n = 0;
    for (const auto& r : rows.as_array()) {
        if (++n > 500) break;
        h += "<tr>";
        for (const auto& c : r.as_array()) h += "<td class=\"n\">" + esc(c.is_string() ? c.as_string() : jsonable_text(c)) + "</td>";
        h += "</tr>\n";
    }
    return h + "</table></details>\n";
}

std::string result_section(const Json& res, const Lang& L, int level, const std::string& file_dir, bool verdicts) {
    Json r = res;
    // a result summarised without rows (large data): the rows come from its file when it is there
    if (arr(r, "rows").size() == 0 && !file_dir.empty()) {
        std::string f = str(r, "file");
        if (!f.empty()) {
            fs::path p = fs::path(f).is_absolute() ? fs::path(f) : fs::path(file_dir) / f;
            std::error_code ec;
            if (fs::exists(p, ec)) try {
                    r = Json::load(p.string());
                } catch (const std::exception&) {
                }
        }
    }
    std::string hn = "h" + std::to_string(level);
    std::string h = "<" + hn + ">" + esc(str(r, "func")) + " " + esc(L.tx(str(r, "title"))) + " " + badge(str(r, "verdict"), L) + "</" + hn + ">\n";
    if (verdicts) h += verdict_table(arr(r, "verdicts"), L);   // in a run: the step's table has them
    h += derived_table(r.find("derived") ? r["derived"] : Json::object(), L);
    h += notes_list(arr(r, "notes"), L);
    const Json& cols = arr(r, "columns");
    const Json& rows = arr(r, "rows");
    if (cols.size() && rows.size() >= 2) {
        auto num = numeric_columns(rows, cols.size());
        if (num.size() >= 2) {
            std::vector<std::string> names;
            for (const auto& c : cols.as_array()) names.push_back(c.is_string() ? c.as_string() : "");
            std::vector<std::size_t> ys(num.begin() + 1, num.end());
            h += svg_plot(names, rows, num[0], ys, L);
        }
    }
    h += data_table(r);
    if (const Json* sub = r.find("sub"); sub && sub->is_array())
        for (const auto& s : sub->as_array()) h += result_section(s, L, std::min(level + 1, 6), file_dir, verdicts);
    return h;
}

std::string meta_row(const std::string& k, const std::string& v) { return "<tr><td>" + esc(k) + "</td><td>" + esc(v) + "</td></tr>"; }

}  // namespace

// ---------------------------------------------------------------- SVG
std::string svg_plot(const std::vector<std::string>& columns, const Json& rows, std::size_t x, const std::vector<std::size_t>& ys_in,
                     const Lang& L, int width, int height) {
    static const char* COL[] = {"#1f5fbf", "#d0600a", "#1d8a3a", "#a0208c"};
    std::vector<std::size_t> ys(ys_in.begin(), ys_in.begin() + static_cast<std::ptrdiff_t>(std::min<std::size_t>(ys_in.size(), 4)));
    double x0 = INFINITY, x1 = -INFINITY, y0 = INFINITY, y1 = -INFINITY;
    auto num = [](const Json& r, std::size_t c, double& out) {
        if (!r.is_array() || c >= r.size() || !r[c].is_number() || r[c].is_bool()) return false;
        out = r[c].as_double();
        return std::isfinite(out);
    };
    for (const auto& r : rows.as_array()) {
        double xv, yv;
        if (!num(r, x, xv)) continue;
        for (std::size_t y : ys)
            if (num(r, y, yv)) {
                x0 = std::min(x0, xv), x1 = std::max(x1, xv), y0 = std::min(y0, yv), y1 = std::max(y1, yv);
            }
    }
    if (!(x1 >= x0) || !(y1 >= y0)) return "";
    if (x1 == x0) x0 -= 1, x1 += 1;
    if (y1 == y0) y0 -= std::abs(y0) * 0.1 + 1, y1 += std::abs(y1) * 0.1 + 1;
    double pad = (y1 - y0) * 0.05;
    y0 -= pad, y1 += pad;
    const double ml = 62, mr = 12, mt = 10, mb = 44;
    const double pw = width - ml - mr, ph = height - mt - mb;
    auto X = [&](double v) { return ml + (v - x0) / (x1 - x0) * pw; };
    auto Y = [&](double v) { return mt + (1 - (v - y0) / (y1 - y0)) * ph; };
    char b[256];
    std::string s = "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"" + std::to_string(width) + "\" height=\"" + std::to_string(height) +
                    "\" viewBox=\"0 0 " + std::to_string(width) + " " + std::to_string(height) +
                    "\" font-family=\"Noto Sans,Arial,sans-serif\" font-size=\"10\">\n";
    std::snprintf(b, sizeof b, "<rect x=\"%.1f\" y=\"%.1f\" width=\"%.1f\" height=\"%.1f\" fill=\"#fff\" stroke=\"#444\"/>\n", ml, mt, pw, ph);
    s += b;
    for (double t : ticks(x0, x1, 6)) {
        std::snprintf(b, sizeof b, "<line x1=\"%.1f\" y1=\"%.1f\" x2=\"%.1f\" y2=\"%.1f\" stroke=\"#ddd\"/>", X(t), mt, X(t), mt + ph);
        s += b;
        std::snprintf(b, sizeof b, "<text x=\"%.1f\" y=\"%.1f\" text-anchor=\"middle\">", X(t), mt + ph + 13);
        s += b + esc(tick_text(t, L)) + "</text>\n";
    }
    for (double t : ticks(y0, y1, 5)) {
        std::snprintf(b, sizeof b, "<line x1=\"%.1f\" y1=\"%.1f\" x2=\"%.1f\" y2=\"%.1f\" stroke=\"#ddd\"/>", ml, Y(t), ml + pw, Y(t));
        s += b;
        std::snprintf(b, sizeof b, "<text x=\"%.1f\" y=\"%.1f\" text-anchor=\"end\">", ml - 4, Y(t) + 3.5);
        s += b + esc(tick_text(t, L)) + "</text>\n";
    }
    std::snprintf(b, sizeof b, "<text x=\"%.1f\" y=\"%.1f\" text-anchor=\"middle\">", ml + pw / 2, static_cast<double>(height) - 18);
    s += b + esc(x < columns.size() ? columns[x] : "") + "</text>\n";
    double lx = ml;
    for (std::size_t k = 0; k < ys.size(); ++k) {
        std::string pts;
        int n = 0;
        for (const auto& r : rows.as_array()) {
            double xv, yv;
            if (!num(r, x, xv) || !num(r, ys[k], yv)) continue;
            std::snprintf(b, sizeof b, "%.1f,%.1f ", X(xv), Y(yv));
            pts += b;
            ++n;
        }
        if (n > 1) s += "<polyline fill=\"none\" stroke=\"" + std::string(COL[k]) + "\" stroke-width=\"1.5\" points=\"" + pts + "\"/>\n";
        if (n <= 40)   // markers for short series
            for (const auto& r : rows.as_array()) {
                double xv, yv;
                if (!num(r, x, xv) || !num(r, ys[k], yv)) continue;
                std::snprintf(b, sizeof b, "<circle cx=\"%.1f\" cy=\"%.1f\" r=\"2.2\" fill=\"%s\"/>", X(xv), Y(yv), COL[k]);
                s += b;
            }
        // legend below the axis label
        std::snprintf(b, sizeof b, "<rect x=\"%.1f\" y=\"%.1f\" width=\"10\" height=\"3\" fill=\"%s\"/><text x=\"%.1f\" y=\"%.1f\">", lx,
                      static_cast<double>(height) - 6, COL[k], lx + 13, static_cast<double>(height) - 2.5);
        s += b + esc(ys[k] < columns.size() ? columns[ys[k]] : "") + "</text>\n";
        lx += 20 + 6.2 * static_cast<double>(ys[k] < columns.size() ? columns[ys[k]].size() : 1);
    }
    return s + "</svg>\n";
}

// ---------------------------------------------------------------- documents
std::string run_html(const Json& run, const Lang& L) {
    std::string pid = str(run, "procedure");
    Json proc;
    try {
        proc = load_procedure(pid);
    } catch (const std::exception&) {
    }
    std::map<std::string, Json> defs;
    if (proc.is_object())
        for (const auto& st : proc["steps"].as_array()) defs[st["id"].as_string()] = st;
    std::vector<std::string> order;
    for (const auto& o : arr(run, "order").as_array()) order.push_back(o.as_string());
    const Json& steps = run.find("steps") ? run["steps"] : Json::object();
    if (order.empty() && steps.is_object())
        for (const auto& [k, v] : steps.as_object()) order.push_back(k);

    std::string title = L.tx(str(run, "title", pid));
    std::string h = "<h1>" + esc(title) + " " + badge(str(run, "verdict"), L) + "</h1>\n<table class=\"meta\">";
    h += meta_row(L.tr("rep.board"), str(run, "board"));
    h += meta_row(L.tr("rep.procedure"), pid + (str(run, "src").empty() ? "" : " (" + str(run, "src") + ")"));
    h += meta_row(L.tr("rep.started"), str(run, "t_start"));
    h += meta_row(L.tr("rep.ended"), str(run, "t_end"));
    std::map<std::string, int> count;
    int done = 0;
    for (const auto& id : order)
        if (const Json* e = steps.find(id)) {
            ++count[str(*e, "status")];
            ++done;
        }
    std::string tally;
    for (const char* v : {PASS, MARGINAL, FAIL, INFO, SKIPPED})
        if (count[v]) tally += (tally.empty() ? "" : ", ") + verdict_text(v, L) + " " + std::to_string(count[v]);
    h += meta_row(L.tr("rep.steps"), L.tr("rep.steps_done", {done, order.size()}) + (tally.empty() ? "" : " (" + tally + ")"));
    h += "</table>\n";

    // ---- summary
    h += "<h2>" + esc(L.tr("rep.summary")) + "</h2>\n<table><tr><th>#</th><th>" + esc(L.tr("rep.col_step")) + "</th><th>" + esc(L.tr("rep.col_title")) +
         "</th><th>" + esc(L.tr("res.col_verdict")) + "</th><th>" + esc(L.tr("res.notes")) + "</th></tr>\n";
    int n = 0;
    for (const auto& id : order) {
        const Json* e = steps.find(id);
        auto d = defs.find(id);
        std::string t = d != defs.end() ? str(d->second, "title") : "";
        ++n;
        h += "<tr><td class=\"n\">" + std::to_string(n) + "</td><td><a href=\"#s" + std::to_string(n) + "\">" + esc(id) + "</a></td><td>" +
             esc(L.tx(t)) + "</td><td>" + (e ? badge(str(*e, "status"), L) : "-") + "</td><td class=\"note\">" +
             esc(e ? L.tx_list(str(*e, "note")) : L.tr("rep.not_run")) + "</td></tr>\n";
    }
    h += "</table>\n";

    // ---- steps
    h += "<h2>" + esc(L.tr("rep.steps")) + "</h2>\n";
    n = 0;
    for (const auto& id : order) {
        ++n;
        const Json* e = steps.find(id);
        auto d = defs.find(id);
        const Json def = d != defs.end() ? d->second : Json::object();
        h += "<div class=\"step\" id=\"s" + std::to_string(n) + "\">\n<h3>" + std::to_string(n) + ". " + esc(L.tx(str(def, "title", id))) + " " +
             (e ? badge(str(*e, "status"), L) : "") + " <span class=\"small\">" + esc(id) + (str(def, "kind").empty() ? "" : ", " + str(def, "kind")) +
             "</span></h3>\n";
        if (!str(def, "text").empty()) h += "<p class=\"text\">" + esc(L.tx(str(def, "text"))) + "</p>\n";
        if (!str(def, "confirm").empty()) h += "<p class=\"text\">" + esc(L.tr("rep.confirm", {L.tx(str(def, "confirm"))})) + "</p>\n";
        if (!e) {
            h += "<p class=\"note\">" + esc(L.tr("rep.not_run")) + "</p>\n</div>\n";
            continue;
        }
        h += verdict_table(arr(*e, "verdicts"), L);
        if (!str(*e, "note").empty()) h += "<p class=\"note\">" + esc(L.tx_list(str(*e, "note"))) + "</p>\n";
        if (!str(*e, "op_note").empty()) h += "<p>" + esc(L.tr("rep.op_note", {str(*e, "op_note")})) + "</p>\n";
        for (const auto& r : arr(*e, "results").as_array()) h += result_section(r, L, 4, "", false);
        h += "</div>\n";
    }
    return page(title + " - " + str(run, "board"), h, L);
}

std::string two_board_html(const Json& rep, const Lang& L, const std::string& base_dir) {
    std::string title = L.tr("rep.two_board");
    std::string h = "<h1>" + esc(title) + " " + badge(str(rep, "verdict"), L) + "</h1>\n<table class=\"meta\">";
    if (const Json* bs = rep.find("boards"); bs && bs->is_object())
        for (const auto& [role, b] : bs->as_object()) h += meta_row(L.tr("msg.board", {role}), str(b, "serial") + "  (" + str(b, "port") + ")");
    const Json cable = rep.find("cable") ? rep["cable"] : Json::object();
    std::string cab = str(cable, "name", "?");
    if (const Json* lm = cable.find("length_m"); lm && lm->is_number()) cab += ", " + L.tr("rep.length", {lm->as_double()});
    if (const Json* ld = cable.find("loss_db"); ld && ld->is_number()) cab += ", " + L.tr("rep.loss", {ld->as_double()});
    h += meta_row(L.tr("rep.cable"), cab);
    h += meta_row(L.tr("rep.created"), str(rep, "created"));
    h += "</table>\n";
    // ---- summary: one row per test, one column per direction
    std::vector<std::string> tests, dirs;
    std::map<std::pair<std::string, std::string>, const Json*> by;
    for (const auto& t : arr(rep, "tests").as_array()) {
        std::string id = str(t, "test"), d = str(t, "direction");
        if (std::find(tests.begin(), tests.end(), id) == tests.end()) tests.push_back(id);
        if (std::find(dirs.begin(), dirs.end(), d) == dirs.end()) dirs.push_back(d);
        by[{id, d}] = &t;
    }
    h += "<h2>" + esc(L.tr("rep.summary")) + "</h2>\n<table><tr><th>" + esc(L.tr("rep.col_test")) + "</th><th>" + esc(L.tr("rep.col_title")) + "</th>";
    for (const auto& d : dirs) h += "<th>" + esc(d) + "</th>";
    h += "</tr>\n";
    for (const auto& id : tests) {
        std::string t;
        for (const auto& d : dirs)
            if (auto it = by.find({id, d}); it != by.end()) t = str(*it->second, "title");
        h += "<tr><td>" + esc(id) + "</td><td>" + esc(L.tx(t)) + "</td>";
        for (const auto& d : dirs) {
            auto it = by.find({id, d});
            h += "<td>" + (it != by.end() ? badge(str(*it->second, "verdict"), L) : std::string("-")) + "</td>";
        }
        h += "</tr>\n";
    }
    h += "</table>\n";
    // ---- tests
    h += "<h2>" + esc(L.tr("rep.tests")) + "</h2>\n";
    for (const auto& t : arr(rep, "tests").as_array()) {
        h += "<div class=\"test step\">\n<h3>" + esc(str(t, "test") + " " + L.tx(str(t, "title")) + ", " + str(t, "direction")) + " " +
             badge(str(t, "verdict"), L) + "</h3>\n";
        if (!str(t, "board").empty()) h += "<p class=\"small\">" + esc(L.tr("rep.judged_on", {str(t, "board")})) + "</p>\n";
        // the full result (plots) from its file, else the summary in the report
        Json full;
        std::string f = str(t, "file");
        if (!f.empty()) {
            fs::path p(f);
            std::error_code ec;
            if (!fs::exists(p, ec) && !base_dir.empty()) p = fs::path(base_dir) / p.filename();
            if (fs::exists(p, ec)) try {
                    full = Json::load(p.string());
                } catch (const std::exception&) {
                }
        }
        if (full.is_object()) {
            full["title"] = str(t, "title", str(full, "title"));
            std::string sec = result_section(full, L, 4, base_dir);
            h += sec.substr(sec.find("</h4>") + 6);   // the heading is the test's
        } else {
            h += verdict_table(arr(t, "verdicts"), L);
            h += derived_table(t.find("derived") ? t["derived"] : Json::object(), L);
            h += notes_list(arr(t, "notes"), L);
        }
        h += "</div>\n";
    }
    const Json& ev = arr(rep, "interlock_events");
    if (ev.size()) {
        h += "<h2>" + esc(L.tr("rep.interlock")) + "</h2>\n<details><summary>" + std::to_string(ev.size()) + "</summary><table>";
        for (const auto& e : ev.as_array())
            h += "<tr><td class=\"n\">" + esc(val(e["t"], L)) + "</td><td>" + esc(str(e, "role")) + "</td><td>" + esc(str(e, "action")) + "</td></tr>";
        h += "</table></details>\n";
    }
    return page(title, h, L);
}

std::string result_html(const Json& res, const Lang& L) {
    std::string title = str(res, "func") + " " + L.tx(str(res, "title"));
    std::string h = "<table class=\"meta\">";
    if (!str(res, "board").empty()) h += meta_row(L.tr("rep.board"), str(res, "board"));
    if (!str(res, "block").empty()) h += meta_row(L.tr("rep.block"), str(res, "block"));
    h += meta_row(L.tr("rep.started"), str(res, "t_start"));
    h += meta_row(L.tr("rep.ended"), str(res, "t_end"));
    h += "</table>\n";
    std::string sec = result_section(res, L, 1, "");
    return page(title, sec.substr(0, sec.find("</h1>") + 6) + h + sec.substr(sec.find("</h1>") + 6), L);
}

std::string html(const Json& doc, const Lang& lang, const std::string& base_dir) {
    std::string kind = str(doc, "kind");
    if (kind == "afe_run") return run_html(doc, lang);
    if (kind.rfind("two-board report", 0) == 0) return two_board_html(doc, lang, base_dir);
    if (doc.is_object() && doc.find("func") && doc.find("verdicts")) return result_html(doc, lang);
    throw std::invalid_argument("not a run, two-board report or result: kind '" + kind + "'");
}

std::string write(const std::string& json_path, const std::string& out_path, const Lang& lang) {
    Json doc = Json::load(json_path);
    std::string out = out_path;
    if (out.empty()) out = (fs::path(json_path).parent_path() / (fs::path(json_path).stem().string() + "." + lang.code + ".html")).string();
    std::string h = html(doc, lang, fs::path(json_path).parent_path().string());
    if (fs::path(out).has_parent_path()) fs::create_directories(fs::path(out).parent_path());
    std::ofstream f(out, std::ios::binary);
    f << h;
    if (!f) throw std::runtime_error("cannot write " + out);
    return out;
}

}  // namespace afe::report

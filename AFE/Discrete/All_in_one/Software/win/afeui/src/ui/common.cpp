// common.cpp - helpers shared by the windows: field widgets over the board worker,
// counter rates, strip-chart histories, the function table of section 3.
#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <map>

#include "afe/regmap.hpp"
#include "app/app.hpp"

namespace afeui::ui {

namespace {
// printf with the decimal separator of the UI language for the float conversions only
// (%s texts, %d, %x stay as they are): each conversion is formatted on its own
std::string vfmt(const char* f, va_list ap, char decimal) {
    std::string out;
    char buf[512];
    const char* p = f;
    while (*p) {
        if (*p != '%') {
            out += *p++;
            continue;
        }
        if (p[1] == '%') {
            out += '%';
            p += 2;
            continue;
        }
        const char* a = p++;
        while (*p && std::strchr("-+ #0", *p)) ++p;
        int stars = 0;
        auto digits = [&] {
            if (*p == '*') {
                ++stars;
                ++p;
            } else {
                while (*p >= '0' && *p <= '9') ++p;
            }
        };
        digits();
        if (*p == '.') {
            ++p;
            digits();
        }
        int longs = 0;
        bool size_t_ = false;
        while (*p && std::strchr("hlLzjt", *p)) {
            if (*p == 'l') ++longs;
            if (*p == 'z' || *p == 'j' || *p == 't') size_t_ = true;
            ++p;
        }
        char conv = *p ? *p++ : 0;
        std::string spec(a, static_cast<std::size_t>(p - a));
        int sv[2] = {0, 0};
        for (int k = 0; k < stars; ++k) sv[k] = va_arg(ap, int);
        auto put = [&](auto v) {
            if (stars == 2) std::snprintf(buf, sizeof buf, spec.c_str(), sv[0], sv[1], v);
            else if (stars == 1) std::snprintf(buf, sizeof buf, spec.c_str(), sv[0], v);
            else std::snprintf(buf, sizeof buf, spec.c_str(), v);
            out += buf;
        };
        switch (conv) {
        case 'd': case 'i': case 'u': case 'x': case 'X': case 'o': case 'c':
            if (size_t_) put(va_arg(ap, std::size_t));
            else if (longs >= 2) put(va_arg(ap, long long));
            else if (longs == 1) put(va_arg(ap, long));
            else put(va_arg(ap, int));
            break;
        case 'f': case 'F': case 'g': case 'G': case 'e': case 'E': {
            std::size_t at = out.size();
            put(va_arg(ap, double));
            if (decimal != '.') std::replace(out.begin() + static_cast<std::ptrdiff_t>(at), out.end(), '.', decimal);
            break;
        }
        case 's': put(va_arg(ap, const char*)); break;
        case 'p': put(va_arg(ap, void*)); break;
        default: out += spec; break;
        }
    }
    return out;
}
}  // namespace

std::string fmt(const char* f, ...) {
    va_list ap;
    va_start(ap, f);
    std::string s = vfmt(f, ap, afe::current_lang()->decimal);
    va_end(ap);
    return s;
}

std::string cfmt(const char* f, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, f);
    std::vsnprintf(buf, sizeof buf, f, ap);
    va_end(ap);
    return buf;
}

std::string hex(std::uint32_t v, int digits) {
    char buf[16];
    std::snprintf(buf, sizeof buf, "%0*X", digits, v);
    return buf;
}

// ====================================================================== BlockView
BlockView::BlockView(App& a, const std::string& r, const std::string& b)
    : app(a), role(r), block(b), s(a.snapshot(r)), rb(afe::regmap::block(b)) {}

std::uint32_t BlockView::field(const std::string& r, const std::string& f) const {
    return afe::regmap::field(afe::regmap::reg(rb, r), f).get(reg(r));
}

void BlockView::job(const std::string& what, BoardWorker::Job j) { app.board(role).post(block + ": " + what, std::move(j)); }

void BlockView::write_field(const std::string& r, const std::string& f, std::int64_t v) {
    std::string b = block;
    bool verify = app.settings.verify;
    job(r + "." + f + " = " + std::to_string(v), [b, r, f, v, verify](BoardCtx& c) {
        c.s().driver(b).set(r, {{f, afe::FieldValue(v)}}, verify);
    });
}

void BlockView::write_field(const std::string& r, const std::string& f, const std::string& e) {
    std::string b = block;
    bool verify = app.settings.verify;
    job(r + "." + f + " = " + e, [b, r, f, e, verify](BoardCtx& c) { c.s().driver(b).set(r, {{f, afe::FieldValue(e)}}, verify); });
}

void BlockView::write_reg(const std::string& r, std::uint32_t v) {
    std::string b = block;
    bool verify = app.settings.verify;
    job(r + " = " + std::to_string(v), [b, r, v, verify](BoardCtx& c) { c.s().driver(b).write(r, v, verify); });
}

void BlockView::banner() {
    const skin::Palette& p = skin::pal();
    if (!s.connected()) {
        ImGui::PushStyleColor(ImGuiCol_Text, p.accent_bad);
        ImGui::TextUnformatted(tr(s.link == LinkState::Lost ? "blk.link_lost" : "blk.not_connected").c_str());
        ImGui::PopStyleColor();
    } else if (!live()) {
        double age = s.age(block);
        ImGui::PushStyleColor(ImGuiCol_Text, p.accent_warn);
        ImGui::TextUnformatted(tr("blk.not_selected", {std::to_string(rb.sw >> 1) + std::to_string(rb.sw & 1), block,
                                                       age < 0 ? tr("blk.never_read") : tr("blk.age", {age})})
                                   .c_str());
        ImGui::PopStyleColor();
    }
    disabled_ = !live();
    if (disabled_) ImGui::BeginDisabled();
}

void BlockView::end() {
    if (disabled_) ImGui::EndDisabled();
    disabled_ = false;
}

bool BlockView::check(const char* label, const std::string& r, const std::string& f) {
    bool v = field(r, f) != 0;
    ImGui::PushID((r + "." + f).c_str());
    bool ch = skin::Checkbox(label, &v, !disabled_);
    ImGui::PopID();
    if (ch) write_field(r, f, v ? 1 : 0);
    return ch;
}

void BlockView::checks(const std::string& r, const std::vector<std::string>& except) {
    const auto& R = afe::regmap::reg(rb, r);
    bool first = true;
    for (const auto& f : R.fields) {
        std::string n(f.name);
        if (f.access != afe::regmap::Access::RW || f.msb != f.lsb || n.rfind("RSVD", 0) == 0) continue;
        if (std::find(except.begin(), except.end(), n) != except.end()) continue;
        if (!first) ImGui::SameLine(0, skin::px(12));
        first = false;
        check(n.c_str(), r, n);
    }
}

bool BlockView::combo(const char* label, const std::string& r, const std::string& f, float width) {
    const auto& F = afe::regmap::field(afe::regmap::reg(rb, r), f);
    std::uint32_t cur = field(r, f);
    std::string preview = afe::regmap::label(F, cur);
    if (width > 0) ImGui::SetNextItemWidth(width);
    bool changed = false;
    ImGui::PushID((r + "." + f).c_str());
    if (ImGui::BeginCombo(label, preview.c_str())) {
        if (!F.enums.empty()) {
            for (const auto& e : F.enums) {
                std::string n(e.name);
                if (n.rfind("RSVD", 0) == 0) continue;
                if (skin::Selectable(n.c_str(), e.value == cur)) {
                    write_field(r, f, n);
                    changed = true;
                }
            }
        } else {
            for (std::uint32_t v = 0; v < (1u << afe::regmap::field_width(F)) && v < 64; ++v)
                if (skin::Selectable(std::to_string(v).c_str(), v == cur)) {
                    write_field(r, f, static_cast<std::int64_t>(v));
                    changed = true;
                }
        }
        ImGui::EndCombo();
    }
    ImGui::PopID();
    return changed;
}

bool BlockView::radios(const std::string& r, const std::string& f, const std::vector<std::pair<std::string, std::string>>& items) {
    const auto& F = afe::regmap::field(afe::regmap::reg(rb, r), f);
    std::uint32_t cur = field(r, f);
    bool changed = false;
    bool first = true;
    ImGui::PushID((r + "." + f).c_str());
    for (const auto& e : F.enums) {
        std::string n(e.name), shown = n;
        if (n.rfind("RSVD", 0) == 0) continue;
        if (!items.empty()) {
            auto it = std::find_if(items.begin(), items.end(), [&](const auto& p) { return p.first == n; });
            if (it == items.end()) continue;
            shown = it->second;
        }
        if (!first) ImGui::SameLine(0, skin::px(10));
        first = false;
        if (skin::Radio(shown.c_str(), e.value == cur, !disabled_) && e.value != cur) {
            write_field(r, f, n);
            changed = true;
        }
    }
    ImGui::PopID();
    return changed;
}

bool BlockView::input(const char* label, const std::string& r, const std::string& f, int lo, int hi, float width, int step) {
    int v = static_cast<int>(field(r, f));
    ImGui::PushID((r + "." + f).c_str());
    bool ch = input_int(label, &v, step, width);
    ImGui::PopID();
    if (ch) write_field(r, f, std::clamp(v, lo, hi));
    return ch;
}

bool BlockView::input_reg(const char* label, const std::string& r, int lo, int hi, float width, int step) {
    int v = static_cast<int>(reg(r));
    ImGui::PushID(r.c_str());
    bool ch = input_int(label, &v, step, width);
    ImGui::PopID();
    if (ch) write_reg(r, static_cast<std::uint32_t>(std::clamp(v, lo, hi)));
    return ch;
}

void BlockView::pulse(const char* label, const std::string& r, const std::string& f) {
    ImGui::PushID((r + "." + f).c_str());
    if (skin::Button(label, ImVec2(0, 0), false, !disabled_)) {
        std::string b = block;
        job(tr("job.pulse", {r + "." + f}), [b, r, f](BoardCtx& c) { c.s().driver(b).pulse(r, f); });
    }
    ImGui::PopID();
}

void BlockView::lamp(const char* label, const std::string& r, const std::string& f, ImU32 on_col, bool invert) {
    bool k = known(r);
    bool on = k && ((field(r, f) != 0) != invert);
    skin::Lamp(label, on, on_col ? on_col : skin::pal().accent_ok, k);
}

void BlockView::value(const char* label, const std::string& text) {
    ImGui::TextUnformatted(label);
    ImGui::SameLine(skin::px(130));
    ImGui::TextUnformatted(text.c_str());
}

bool input_int(const char* label, int* v, int step, float width) {
    ImGui::PushID(label);
    const ImGuiStyle& st = ImGui::GetStyle();
    float bw = ImGui::GetFrameHeight();
    float w = width > 0 ? width : skin::px(110);
    char buf[32];
    std::snprintf(buf, sizeof buf, "%d", *v);
    ImGui::SetNextItemWidth(std::max(skin::px(30), w - 2 * (bw + st.ItemInnerSpacing.x)));
    bool commit = false;
    if (ImGui::InputText("##t", buf, sizeof buf,
                         ImGuiInputTextFlags_CharsDecimal | ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll)) {
        char* end = nullptr;
        long x = std::strtol(buf, &end, 10);
        if (end != buf) {
            *v = static_cast<int>(x);
            commit = true;
        }
    }
    ImGui::SameLine(0, st.ItemInnerSpacing.x);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0, st.FramePadding.y));
    if (skin::Button("-", ImVec2(bw, bw))) {
        *v -= step;
        commit = true;
    }
    ImGui::SameLine(0, st.ItemInnerSpacing.x);
    if (skin::Button("+", ImVec2(bw, bw))) {
        *v += step;
        commit = true;
    }
    ImGui::PopStyleVar();
    const char* end = ImGui::FindRenderedTextEnd(label);
    if (end != label) {
        ImGui::SameLine(0, st.ItemInnerSpacing.x);
        ImGui::TextUnformatted(label, end);
    }
    ImGui::PopID();
    return commit;
}

// ====================================================================== rates, histories
namespace {
struct RateState {
    std::uint32_t v = 0;
    double t = -1, rate = 0;
};
std::map<std::string, RateState> g_rates;
std::map<std::string, std::vector<std::pair<double, double>>> g_hist;
}  // namespace

void reset_state() {
    g_rates.clear();
    g_hist.clear();
}

double rate(const std::string& key, std::uint32_t value, double t, std::uint32_t mask) {
    RateState& r = g_rates[key];
    if (r.t < 0 || t < r.t) {
        r = RateState{value, t, 0};
        return 0;
    }
    if (t - r.t >= 0.25) {
        r.rate = static_cast<double>((value - r.v) & mask) / (t - r.t);
        r.v = value;
        r.t = t;
    }
    return r.rate;
}

void history(const std::string& key, double t, double v, std::size_t max) {
    auto& h = g_hist[key];
    if (!h.empty() && t <= h.back().first) return;
    h.emplace_back(t, v);
    if (h.size() > max) h.erase(h.begin(), h.begin() + static_cast<long>(h.size() - max));
}

const std::vector<std::pair<double, double>>* history_of(const std::string& key) {
    auto it = g_hist.find(key);
    return it == g_hist.end() ? nullptr : &it->second;
}

// ====================================================================== functions of section 3
const std::vector<FunctionSpec>& function_specs() {
    static const std::vector<FunctionSpec> specs = {
        {"T3", "tx_dac", "TX", "DAC override", {{{"code", "i", ""}}, {{"amp", "i", ""}}, {{"expert", "b", "false"}}}},
        {"T8", "tx_amp_steps", "TX", "TX_AMP steps",
         {{{"amps", "il", "range(0, 16)"}}, {{"dwell", "d", "0.5"}}, {{"start", "b", "true"}}, {{"measure", "b", "true"}},
          {{"what", "s", "amplitude"}}}},
        {"X8", "rx_counter_rates", "RX", "Counter rates", {{{"dwell", "d", "1.0"}}}},
        {"X4", "rx_capture_decode", "RX", "Capture + decode",
         {{{"trig", "s", "SQUELCH_FALL"}}, {{"pre", "i", "64"}}, {{"expect", "json", "\"test_packet\""}},
          {{"verify", "b", "true"}}, {{"timeout", "d", "10.0"}}, {{"save_capture", "b", "true"}}, {{"speed", "s", "HS"}}}},
        {"X3", "rx_tap_sweep", "RX", "Tap sweep",
         {{{"taps", "il", "range(0, 16)"}}, {{"expect", "json", "\"test_packet\""}}, {{"pre", "i", "64"}}, {{"apply", "b", "true"}}}},
        {"X9", "squelch_sweep", "RX", "Squelch sweep",
         {{{"start", "i", "1000"}}, {{"stop", "i", "2000"}}, {{"step", "i", "20"}}, {{"dwell", "d", "0.1"}},
          {{"amplitude_mV", "d", ""}}, {{"apply", "b", "false"}}, {{"target_mV", "i", "125"}}}},
        {"X10", "disc_sweep", "RX", "Disconnect sweep",
         {{{"start", "i", "1000"}}, {{"stop", "i", "2400"}}, {{"step", "i", "20"}}, {{"dwell", "d", "0.1"}},
          {{"amplitude_mV", "d", ""}}, {{"apply", "b", "false"}}, {{"target_mV", "i", "575"}}}},
        {"P5", "pll_vco_curve", "PLL", "VCO tuning curve",
         {{{"start", "i", "0"}}, {{"stop", "i", "4095"}}, {{"step", "i", "50"}}, {{"ext_hz", "d", "26e6"}}}},
        {"P6", "pll_lock_stats", "PLL", "Lock-time statistics",
         {{{"n", "i", "50"}}, {{"off_us", "d", "100.0"}}, {{"settle_s", "d", "0.01"}}}},
        {"P7", "pll_reference_cases", "PLL", "Reference cases",
         {{{"ext_hz", "d", "26e6"}}, {{"settle_s", "d", "0.02"}}, {{"include_ext", "b", "true"}}}},
        {"P8", "pll_phase_stats", "PLL", "Restart phase statistics", {{{"n", "i", "50"}}, {{"off_us", "d", "100.0"}}}},
        {"P9", "pll_stability", "PLL", "Frequency stability",
         {{{"duration", "d", "60.0"}}, {{"interval", "d", "1.0"}}, {{"ext_hz", "d", "26e6"}}}},
        {"D5", "cdr_freq_cal", "CDR", "Frequency calibration",
         {{{"target", "d", "480e6"}}, {{"tol_ppm", "d", "200.0"}}, {{"apply", "b", "true"}}, {{"max_iter", "i", "12"}}}},
        {"D6", "cdr_tuning_curve", "CDR", "Tuning curve",
         {{{"what", "s", "coarse"}}, {{"start", "i", "2000"}}, {{"stop", "i", "4000"}}, {{"step", "i", "100"}}}},
        {"D7", "cdr_packet_test", "CDR", "Packet lock test",
         {{{"length", "i", "32"}}, {{"gap", "i", "15"}}, {{"duration", "d", "2.0"}}, {{"detune_pct", "json", "[0.0, -0.5, 0.5]"}}}},
        {"D8", "cdr_ber", "CDR", "BER test", {{{"duration", "d", "60.0"}}, {{"mode", "s", "PRBS7"}}}},
        {"D9", "cdr_bathtub", "CDR", "Bathtub / eye scan",
         {{{"dwell", "d", "0.5"}}, {{"taps", "il", "range(0, 32)"}}, {{"apply", "b", "true"}}}},
        {"D10", "cdr_ext_data", "CDR", "External data / jitter tolerance [M]",
         {{{"points", "json", "[[0, 0], [-200, 0], [200, 0], [0, 0.2], [0, 0.4]]"}}, {{"dwell", "d", "5.0"}}, {{"settle", "d", "0.2"}}}},
        {"X-1", "loopback", "", "TX > line > RX loopback",
         {{{"amps", "il", "8"}}, {{"taps", "il", "range(0, 16)"}}, {{"pre", "i", "64"}}, {{"tap_sweep", "b", "true"}}}},
        {"X-2", "squelch_matrix", "", "Squelch / disconnect matrix",
         {{{"codes", "il", "150, 187, 225"}}, {{"vsq", "il", "800, 2600, 25"}}, {{"dwell", "d", "0.05"}}, {{"disc", "b", "true"}},
          {{"vdisc", "il", "800, 2400, 25"}}, {{"apply", "b", "false"}}}},
        {"X-3", "tx_rx_cdr", "", "TX > RX > CDR", {{{"duration", "d", "1.0"}}, {{"gap", "i", "256"}}}},
        {"X-4", "pll_cdr", "", "PLL > CDR coarse", {{{"refs", "sl", "24M, 19M2"}}, {{"vtune_steps_mV", "il", "-200, 0, 200"}}}},
    };
    return specs;
}

std::string verdict_label(const std::string& v) {
    // tr-keys: verdict.pass verdict.marginal verdict.fail verdict.info verdict.skipped verdict.none
    if (v.empty()) return tr("verdict.none");
    std::string k = "verdict." + v;
    return afe::current_lang()->has(k) ? tr(k) : v;
}

std::string function_title(const FunctionSpec& s) {
    // tr-keys: fn.cdr_bathtub fn.cdr_ber fn.cdr_ext_data fn.cdr_freq_cal fn.cdr_packet_test fn.cdr_tuning_curve
    // tr-keys: fn.disc_sweep fn.loopback fn.pll_cdr fn.pll_lock_stats fn.pll_phase_stats fn.pll_reference_cases
    // tr-keys: fn.pll_stability fn.pll_vco_curve fn.rx_capture_decode fn.rx_counter_rates fn.rx_tap_sweep
    // tr-keys: fn.squelch_matrix fn.squelch_sweep fn.tx_amp_steps fn.tx_dac fn.tx_rx_cdr
    return tr("fn." + s.fn);
}

const afe::Limit* limit_of(const std::string& id) {
    static const afe::Limits lim = [] {
        try {
            return afe::Limits::load();
        } catch (const std::exception&) {
            return afe::Limits::from_json(afe::Json::parse("{\"limits\": {}}"));
        }
    }();
    return id.empty() ? nullptr : lim.find(id);
}

const FunctionSpec* function_spec(const std::string& fn) {
    for (const auto& s : function_specs())
        if (s.fn == fn) return &s;
    return nullptr;
}

void function_buttons(App& app, const std::string& role, const std::vector<std::string>& fns) {
    bool connected = app.snapshot(role).connected();
    float x0 = ImGui::GetCursorPosX(), avail = ImGui::GetContentRegionAvail().x;
    bool first = true;
    for (const auto& fn : fns) {
        const FunctionSpec* sp = function_spec(fn);
        if (!sp) continue;
        std::string label = sp->code + " " + function_title(*sp) + "...";
        float w = ImGui::CalcTextSize(label.c_str()).x + skin::px(20);
        if (!first) {
            ImGui::SameLine();
            if (ImGui::GetCursorPosX() + w > x0 + avail) ImGui::NewLine();
        }
        first = false;
        if (skin::Button(label.c_str(), ImVec2(0, 0), false, connected)) app.ask_function(role, fn);
    }
}

ImPlotSpec plot_spec(ImU32 col, bool markers) {
    ImPlotSpec s;
    s.LineWeight = skin::px(1);
    if (col) s.LineColor = ImGui::ColorConvertU32ToFloat4(col);
    if (markers) {
        s.Marker = ImPlotMarker_Square;
        s.MarkerSize = skin::px(2);
    }
    return s;
}

// ====================================================================== T5 line diagram
void line_diagram(bool dp_pu, bool hs_term, bool pd0, bool pd1, float w, float h) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 o = ImGui::GetCursorScreenPos();
    const skin::Palette& p = skin::pal();
    float s = skin::px(1);
    auto R = [&](float x0, float y0, float x1, float y1, ImU32 c) {
        dl->AddRectFilled(ImVec2(std::floor(o.x + x0), std::floor(o.y + y0)), ImVec2(std::floor(o.x + x1), std::floor(o.y + y1)), c);
    };
    auto text = [&](float x, float y, const char* t, ImU32 c) { dl->AddText(ImVec2(std::floor(o.x + x), std::floor(o.y + y)), c, t); };
    float lh = ImGui::GetTextLineHeight();
    float yp = h * 0.38f, ym = h * 0.70f, xl = skin::px(40), xr = w - skin::px(50);
    ImU32 on = p.text, off = p.text_disabled;
    // driver box and connector
    R(0, yp - lh, xl, ym + lh, p.face);
    text(skin::px(6), (yp + ym) * 0.5f - lh * 0.5f, "TX", p.text);
    R(xr, yp - lh * 0.5f, w, ym + lh * 0.5f, p.face);
    text(xr + skin::px(4), (yp + ym) * 0.5f - lh * 0.5f, "USB", p.text);
    R(xl, yp, xr, yp + s, on);
    R(xl, ym, xr, ym + s, on);
    text(xr - skin::px(28), yp - lh - s, "D+", p.text);
    text(xr - skin::px(28), ym - lh - s, "D-", p.text);
    // pull-up on D+ to 3.3 V
    float xu = xl + (xr - xl) * 0.18f;
    ImU32 cu = dp_pu ? on : off;
    R(xu, skin::px(4) + lh, xu + s, yp, cu);
    R(xu - skin::px(4), skin::px(4) + lh + skin::px(6), xu + skin::px(5), skin::px(4) + lh + skin::px(18), cu);
    text(xu - skin::px(16), 0, "3V3", cu);
    text(xu + skin::px(8), skin::px(4) + lh + skin::px(6), "1k5", cu);
    // HS terminations 45 ohm to GND on both lines
    float xt = xl + (xr - xl) * 0.45f;
    ImU32 ct = hs_term ? on : off;
    for (float y : {yp, ym}) {
        R(xt, y, xt + s, y + skin::px(14), ct);
        R(xt - skin::px(4), y + skin::px(14), xt + skin::px(5), y + skin::px(24), ct);
    }
    text(xt + skin::px(8), yp + skin::px(6), "45", ct);
    // pull-downs 15k (PD_EN0 on D+, PD_EN1 on D-)
    float xd = xl + (xr - xl) * 0.70f;
    for (int i = 0; i < 2; ++i) {
        float y = i ? ym : yp;
        ImU32 c = (i ? pd1 : pd0) ? on : off;
        R(xd + static_cast<float>(i) * skin::px(30), y, xd + static_cast<float>(i) * skin::px(30) + s, y + skin::px(12), c);
        R(xd + static_cast<float>(i) * skin::px(30) - skin::px(4), y + skin::px(12), xd + static_cast<float>(i) * skin::px(30) + skin::px(5),
          y + skin::px(22), c);
        text(xd + static_cast<float>(i) * skin::px(30) + skin::px(7), y + skin::px(6), "15k", c);
    }
    ImGui::Dummy(ImVec2(w, h));
}

}  // namespace afeui::ui

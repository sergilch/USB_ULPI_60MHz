// session.cpp - see session.hpp
#include "afe/session.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>

namespace afe {

// ====================================================================== console
std::string ConsoleOperator::line(const std::string& prompt) {
    out_ << prompt;
    out_.flush();
    std::string s;
    if (!std::getline(in_, s)) throw Cancelled("input closed");
    auto a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return "";
    auto b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

void ConsoleOperator::ask_switch(Session& s, const std::string& block) {
    const auto& b = regmap::block(block);
    out_ << "\n>>> Set SW1:SW0 = " << (b.sw >> 1) << (b.sw & 1) << " (" << block << " block) on board "
         << s.board_label << ", then wait ...\n";
    out_.flush();
}

std::optional<double> ConsoleOperator::measure(const std::string&, const std::string& prompt, const std::string& unit,
                                               const std::string& role) {
    std::string where = role.empty() ? "" : "board " + role + ": ";
    while (true) {
        std::string a = line("[M] " + where + prompt + " [" + unit + "] (Enter = skip, q = cancel): ");
        if (a.empty()) return std::nullopt;
        if (a == "q" || a == "Q") throw Cancelled(prompt);
        try {
            std::size_t n = 0;
            double v = std::stod(a, &n);
            if (n == a.size()) return v;
        } catch (...) {
        }
        out_ << "    a number, please\n";
    }
}

bool ConsoleOperator::confirm(const std::string& text) {
    std::string a = line("[M] " + text + "  (Enter = done, s = skip, q = cancel): ");
    std::transform(a.begin(), a.end(), a.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (a == "q") throw Cancelled(text);
    return a != "s";
}

// ====================================================================== emulator
EmulatorOperator::EmulatorOperator(std::map<std::string, emu::AioBoard*> boards, bool am)
    : answer_manual(am), boards_(std::move(boards)) {
    if (boards_.empty()) throw std::invalid_argument("EmulatorOperator: no boards");
    first_ = emu::default_truth(*boards_.begin()->second);
    for (auto& [role, b] : boards_) per_role_[role] = emu::default_truth(*b);
}

emu::AioBoard& EmulatorOperator::board_of(const Session& s) {
    auto it = boards_.find(s.role);
    return it != boards_.end() ? *it->second : *boards_.begin()->second;
}

void EmulatorOperator::ask_switch(Session& s, const std::string& block) {
    board_of(s).set_switches(regmap::block(block).sw);
    log.push_back({"switch", s.role, block});
}

std::optional<double> EmulatorOperator::measure(const std::string& key, const std::string& prompt, const std::string&,
                                                const std::string& role) {
    log.push_back({"measure", key, prompt});
    if (!answer_manual) return std::nullopt;
    if (auto it = truth.find(key + "@" + role); it != truth.end()) return it->second();
    if (!role.empty()) {
        auto pr = per_role_.find(role);
        if (pr != per_role_.end()) {
            auto it = pr->second.find(key);
            if (it != pr->second.end()) return it->second();
        }
    }
    if (auto it = truth.find(key); it != truth.end()) return it->second();
    if (auto it = first_.find(key); it != first_.end()) return it->second();
    return std::nullopt;
}

bool EmulatorOperator::confirm(const std::string& text) {
    log.push_back({"confirm", text, ""});
    for (const auto& h : emu::confirm_hooks())
        if (text.rfind(h.prefix, 0) == 0)
            for (auto& kv : boards_) h.apply(*kv.second);
    return true;
}

// ====================================================================== script / replay / recording
std::optional<double> ScriptOperator::measure(const std::string& key, const std::string&, const std::string&,
                                              const std::string& role) {
    log.push_back({"measure", key, ""});
    if (auto it = answers.find(key + "@" + role); it != answers.end()) return it->second;
    if (auto it = answers.find(key); it != answers.end()) return it->second;
    return std::nullopt;
}

const Json& ReplayOperator::next(const std::string& kind, const std::string& what) {
    if (pos_ >= answers_.size()) throw ReplayMismatch("operator answers ended, " + kind + " " + what + " expected");
    const Json& e = answers_[pos_];
    if (e[1].as_string() != kind)
        throw ReplayMismatch("operator answer " + std::to_string(pos_) + ": " + e.dump() + ", now " + kind + " " + what);
    ++pos_;
    return e[2];
}

void ReplayOperator::ask_switch(Session&, const std::string& block) {
    if (next("switch", block).as_string() != block) throw ReplayMismatch("switch to " + block + ", recorded otherwise");
}

std::optional<double> ReplayOperator::measure(const std::string& key, const std::string&, const std::string&,
                                              const std::string&) {
    const Json& a = next("measure", key);
    if (a[0].as_string() != key) throw ReplayMismatch("reading " + key + ", recorded " + a.dump());
    if (a[1].is_null()) return std::nullopt;
    return a[1].as_double();
}

bool ReplayOperator::confirm(const std::string& text) {
    const Json& a = next("confirm", text);
    if (a[0].as_string() != text) throw ReplayMismatch("confirm '" + text + "', recorded " + a.dump());
    return a[1].as_bool();
}

void RecordingOperator::note(const char* kind, Json answer) {
    rec_.note(Json(Json::Array{Json("o"), Json(kind), std::move(answer)}));
}

void RecordingOperator::ask_switch(Session& s, const std::string& block) {
    inner_.ask_switch(s, block);
    note("switch", block);
}

std::optional<double> RecordingOperator::measure(const std::string& key, const std::string& prompt,
                                                 const std::string& unit, const std::string& role) {
    auto v = inner_.measure(key, prompt, unit, role);
    note("measure", Json(Json::Array{Json(key), v ? Json(*v) : Json()}));
    return v;
}

bool RecordingOperator::confirm(const std::string& text) {
    bool ok = inner_.confirm(text);
    note("confirm", Json(Json::Array{Json(text), Json(ok)}));
    return ok;
}

// ====================================================================== session
Session::Session(Link& l, Operator& o, std::string ser, std::string rl, std::string od, std::optional<std::string> caldir,
                 const Limits* lim, double st)
    : link(l), op(&o), serial(std::move(ser)), role(std::move(rl)), outdir(std::move(od)),
      own_limits(lim ? Limits() : Limits::load()), limits(lim ? lim : &own_limits), switch_timeout(st),
      board_label(serial) {
    std::string cd = caldir ? *caldir : (outdir.empty() ? "" : (std::filesystem::path(outdir) / "calib").string());
    cal = cd.empty() ? Calibration("", serial) : Calibration::for_board(cd, serial);
}

BlockDriver& Session::driver(const std::string& name) {
    auto it = drivers_.find(name);
    if (it == drivers_.end()) {
        Json calib = Json::object();
        for (const char* k : {"sq_ratio", "dc_ratio"}) {
            Json v = cal.get(std::string("rx.") + k);
            if (v.is_number() && v.as_double() != 0.0) calib[k] = v;
        }
        it = drivers_.emplace(name, make_driver(name, link, calib)).first;
    }
    return *it->second;
}

std::string Session::current() { return std::string(link.identify().name); }

BlockDriver& Session::block(const std::string& name_in) {
    std::string name = name_in;
    std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    const auto& want = regmap::block(name);
    try {
        if (link.read_id() == want.id) return driver(name);
    } catch (const LinkError&) {
    }
    if (link.select(want)) return driver(name);   // FW-1; an older bitstream needs the switches
    op->ask_switch(*this, name);
    double t_end = clock().now() + switch_timeout;
    while (clock().now() < t_end) {
        try {
            if (link.read_id() == want.id) return driver(name);
        } catch (const LinkError&) {
            try {
                link.resync();
            } catch (const LinkError&) {
            }
        }
        clock().sleep(0.05);
    }
    throw BlockMismatch(want, link.read_id());
}

std::optional<double> Session::measure(const std::string& key, const std::string& prompt, const std::string& unit) {
    return op->measure(key, prompt, unit, bench ? role : "");
}

ResultPtr Session::new_result(const std::string& func, const std::string& title, std::optional<std::string> blk,
                              Json settings, std::vector<std::string> columns) {
    auto r = std::make_shared<Result>(func, title, std::move(blk), board_label, std::move(settings), std::move(columns),
                                      limits);
    results.push_back(r);
    return r;
}

std::optional<std::string> Session::finish(Result& r, bool save) {
    if (save && !outdir.empty()) return r.save(outdir);
    return std::nullopt;
}

}  // namespace afe

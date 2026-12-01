// procedure.hpp - step-list procedures (Q1; T9, X11, P10, D11, X-5), port of
// proto/afebench/procedure.py.  The step lists are the JSON copies
// shared/json/procedures/<id>.json of shared/procedures/<id>.yaml (shared/gen_json.py);
// the schema is in the header of procedure.py.
//
//   afe::ProcedureRunner pr(session);
//   afe::Run run = pr.run("pll_bringup");              // JSON in <outdir>/runs
//   std::cout << run.summary();
#pragma once
#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "afe/functions.hpp"

namespace afe {

class ProcedureError : public std::invalid_argument {
public:
    using std::invalid_argument::invalid_argument;
};

std::string procedure_dir();                        // <Software>/shared/json/procedures
std::vector<std::string> available_procedures();
// procedure with includes expanded (step ids "proc/step"), validated; `pid` may be a path
Json load_procedure(const std::string& pid, const Limits* lim = nullptr);

// the Python exception class name a C++ exception stands for (step notes, golden files)
std::string py_error_name(const std::exception& e);

class Run {
public:
    Run(Json proc, const Session& s);
    Json proc;
    std::string board, t_start;
    Json steps = Json::object();   // id -> {status, verdicts, results, values, note}
    std::string path;
    std::string verdict() const;
    Json to_dict() const;
    std::string save(const std::string& outdir);
    std::string summary() const;
};

class ProcedureRunner {
public:
    explicit ProcedureRunner(Session& s, bool save_results = true) : s_(s), save_results_(save_results) {}
    Run run(const std::string& pid, const std::string& resume = "", const std::vector<std::string>& only = {},
            bool stop_on_fail = false, const std::function<void(const Json&)>& progress = nullptr);
    Json step(const Json& st);

private:
    Session& s_;
    bool save_results_;
};

}  // namespace afe

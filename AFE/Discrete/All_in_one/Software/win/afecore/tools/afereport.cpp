// afereport - HTML report of a run, a Y9 two-board report or a result JSON (Q3, S6),
// written by the C++ core or the Python prototype.
//
//   afereport [--lang en|ru|qps] [-o out.html] file.json ...
//
// Without -o each report goes beside its JSON as <stem>.<lang>.html. Exit code 1 when a
// file cannot be read; texts with no translation are listed on stderr (they stay English).
#include <cstdio>
#include <exception>
#include <string>
#include <vector>

#include "afe/lang.hpp"
#include "afe/report.hpp"

int main(int argc, char** argv) {
    std::string lang = "en", out;
    std::vector<std::string> files;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if ((a == "--lang" || a == "-l") && i + 1 < argc) lang = argv[++i];
        else if (a == "-o" && i + 1 < argc) out = argv[++i];
        else if (a == "-h" || a == "--help") {
            std::puts("usage: afereport [--lang en|ru|qps] [-o out.html] file.json ...");
            return 0;
        } else files.push_back(a);
    }
    if (files.empty() || (!out.empty() && files.size() > 1)) {
        std::fputs("usage: afereport [--lang en|ru|qps] [-o out.html] file.json ...  (-o with one file only)\n", stderr);
        return 2;
    }
    int rc = 0;
    try {
        afe::Lang L = afe::Lang::load(lang);
        for (const auto& f : files) {
            try {
                std::printf("%s\n", afe::report::write(f, out, L).c_str());
            } catch (const std::exception& e) {
                std::fprintf(stderr, "%s: %s\n", f.c_str(), e.what());
                rc = 1;
            }
        }
        for (const auto& m : L.missing()) std::fprintf(stderr, "no translation: %s\n", m.c_str());
    } catch (const std::exception& e) {
        std::fprintf(stderr, "language %s: %s\n", lang.c_str(), e.what());
        return 1;
    }
    return rc;
}

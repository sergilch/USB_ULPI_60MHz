// golden_runner.hpp - C++ side of proto/afebench/golden.py: the same operations, the same
// result shapes, and a JSON comparison with float tolerance.  Keep in step with golden.py.
#pragma once
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "afe/blocks.hpp"
#include "afe/emulator.hpp"
#include "afe/json.hpp"
#include "afe/protocol.hpp"
#include "afe/session.hpp"

namespace golden {

std::string golden_dir();                         // <Software>/shared/golden
std::vector<std::string> golden_files();          // *.json there, sorted
std::uint32_t crc32_words(const std::vector<std::uint32_t>& words);

class Runner {
public:
    explicit Runner(afe::Link& link, afe::emu::AioBoard* board = nullptr, afe::Session* session = nullptr)
        : link_(link), board_(board), session_(session) {}
    afe::Json run(const afe::Json& ops);
    afe::Json op(const afe::Json& o);

private:
    afe::Json op_inner(const afe::Json& o);
    afe::Json drv(const std::string& blk, const std::string& m, const afe::Json& o, std::size_t a0);
    afe::BlockDriver& driver(const std::string& name);
    afe::Link& link_;
    afe::emu::AioBoard* board_;
    afe::Session* session_;
    std::map<std::string, std::unique_ptr<afe::BlockDriver>> drv_;
};

afe::Json strip_times(const afe::Json& x);   // without t_start / t_end

// "" when equal; otherwise where and how they differ
std::string diff(const afe::Json& got, const afe::Json& want, const std::string& path = "$", double rel = 1e-9);

}  // namespace golden

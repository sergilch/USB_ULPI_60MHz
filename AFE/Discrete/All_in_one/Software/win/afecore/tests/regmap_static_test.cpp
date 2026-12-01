// regmap_static_test.cpp - compile-time checks of the generated regmap_gen.hpp
// (and a tiny run-time walk).  Linux:   g++ -std=c++20 -Wall -Wextra -Werror -I../include
// regmap_static_test.cpp -o regmap_static_test && ./regmap_static_test
// Also compiled into afecore_tests (win/tests, S4) with AFE_REGMAP_STATIC_NO_MAIN: the static_asserts only.
#include "afe/regmap_gen.hpp"

#include <cstdio>

namespace rm = afe::regmap;

// addresses and IDs (aio_regmap.yaml, checked against the RTL by check_regmap.py)
static_assert(rm::tx::ID_VALUE == 'T' && rm::rx::ID_VALUE == 'R' && rm::pll::ID_VALUE == 'P' && rm::cdr::ID_VALUE == 'C');
static_assert(rm::tx::TERM == 0x0D && rm::rx::DAC_SQ == 0x07 && rm::pll::FCNT == 0x0F && rm::cdr::PERR == 0x22);
static_assert(rm::tx::ADDR_BITS == 4 && rm::rx::CAPTURE_AW == 13);
static_assert(rm::protocol::BAUD == 921600 && rm::protocol::CMD_READ == 0x52);

// field constants
static_assert(rm::tx::ctrl_::SPEED_MASK == 0x0C && rm::tx::ctrl_::SPEED_LS == 2);
static_assert(rm::cdr::ctrl_::CSRC_SHIFT == 3 && rm::cdr::ctrl_::CLR_MASK == 0x80);

// table lookups and derived masks, all constexpr
constexpr const rm::Block* cdr = rm::find_block('C');
static_assert(cdr->id == 0x43 && cdr->sw == 3);
constexpr const rm::Register* cdr_ctrl = rm::find_register(*cdr, "CTRL");
static_assert(cdr_ctrl->reset == 0x04 && cdr_ctrl->rw_mask() == 0x7F && cdr_ctrl->pulse_mask() == 0x80);
static_assert(cdr_ctrl->readback(0xFF) == 0x7F);
constexpr const rm::Register* txlen = rm::find_register(*cdr, "TXLEN");
static_assert(txlen->readback(0) == 1);                       // zero_reads_as
constexpr const rm::Register* fcnt = rm::find_register(*cdr, "FCNT");
static_assert(fcnt->latched && fcnt->nbytes() == 3 && !fcnt->has_reset);
constexpr const rm::Register* daca = rm::find_register(*cdr, "DACA");
static_assert(daca->commit == rm::Commit::HighByte && daca->reset == 2600);
constexpr const rm::Register* pll_ctrl = rm::find_register(*rm::find_block('P'), "CTRL");
static_assert(pll_ctrl->readback(0xFF) == 0x1F && pll_ctrl->pulse_mask() == 0x20);
constexpr const rm::Register* tx_dac = rm::find_register(*rm::find_block('T'), "DAC");
static_assert(tx_dac->commit == rm::Commit::EachByte && tx_dac->fields[0].get(0x8123) == 0x123);
static_assert(rm::find_block('X') == nullptr);

#ifndef AFE_REGMAP_STATIC_NO_MAIN
int main() {
    int regs = 0, fields = 0;
    for (const auto& b : rm::blocks) {
        for (const auto& r : b.registers) {
            ++regs;
            fields += static_cast<int>(r.fields.size());
            if (r.has_reset && r.readback(r.reset) != r.reset) {
                std::printf("FAIL %.*s.%.*s reset\n", int(b.name.size()), b.name.data(), int(r.name.size()), r.name.data());
                return 1;
            }
        }
    }
    std::printf("regmap_gen.hpp: %d blocks, %d registers, %d fields\nTEST PASSED\n",
                int(sizeof rm::blocks / sizeof rm::blocks[0]), regs, fields);
    return 0;
}
#endif

// windows.hpp - factories of the MDI child windows (one .cpp per family)
#pragma once
#include <memory>
#include <string>
#include <vector>

#include "app/app.hpp"

namespace afeui::ui {

std::unique_ptr<Window> make_block_window(const std::string& role, const std::string& block);   // blocks.cpp
std::unique_ptr<Window> make_packet_editor(const std::string& role);                            // blocks.cpp (T2)
std::unique_ptr<Window> make_console(const std::string& role);                                  // console.cpp (R1-R5)
std::unique_ptr<Window> make_log(const std::string& role);                                      // log.cpp (C9)
std::unique_ptr<Window> make_dashboard();                                                       // dashboard.cpp (C6, C7, C12)
std::unique_ptr<Window> make_functions(const std::string& role);                                // functions.cpp
std::unique_ptr<Window> make_capture(const std::string& role, const std::vector<std::uint32_t>& words,
                                     const afe::Json& meta, const std::string& name, int seq);  // capture.cpp (X4-X7, X12)
std::unique_ptr<Window> make_result(const std::string& role, const afe::ResultPtr& r, int seq);  // results.cpp
std::unique_ptr<Window> make_group_main();                                                      // groups.cpp
std::unique_ptr<Window> make_group_procedures();                                                // groups.cpp

}  // namespace afeui::ui

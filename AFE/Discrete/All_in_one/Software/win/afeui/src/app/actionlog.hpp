// actionlog.hpp - debug record of the operator's actions (S6 follow-up): windows opened /
// focused / closed, clicks on buttons, menu items, checkboxes, radio buttons and desktop
// icons, board jobs (start / end / error), language and skin changes, and on Windows an
// unhandled crash (code, address, module; minidump beside the log).  One line per
// action, flushed at once, so the file is complete up to a crash.
//
// Enabled by a Debug build, the command-line flag --debug, or Options > Record user
// actions (debug), which is kept in the settings.  Files: <log dir>/actions_<time>.log
// (Windows: %APPDATA%\AFE Test Bench\logs; the newest 20 are kept).
//
// Line: "hh:mm:ss.mmm  f<frame>  <kind>  <text>  [<window id>]"; the window is the MDI
// window whose body was running (empty outside them).  Thread-safe: the board workers
// write their job lines from their own threads.
#pragma once

#include <string>

namespace afeui::actionlog {

bool start(const std::string& path);   // appends to path (creates its directory); false: cannot open
void stop();
bool enabled();
std::string path();   // the open file ("" when off)

void write(const std::string& kind, const std::string& text);

// UI thread, by the App: the window whose body runs ("" outside), the frame number
void set_context(const std::string& window_id);
void set_frame(int frame);

// a widget label as shown: the "##id" / "###id" suffix removed
std::string label(const char* l);

// a new file name in dir for this start, removing all but the newest keep - 1 old ones
std::string new_file(const std::string& dir, int keep = 20);

}  // namespace afeui::actionlog

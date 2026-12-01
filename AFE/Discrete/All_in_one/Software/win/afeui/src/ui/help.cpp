// help.cpp - help viewer (S6, SOFTWARE_PLAN.md section 7): the Markdown pages of
// shared/lang/<code>/help/*.md (English when a page is missing in the language), shown
// WinHelp-style: Contents / Back buttons, jump links in green underlined text.
//
// Markdown subset: "# " / "## " / "### " headings, paragraphs (lines joined), "- " / "* "
// bullets, "1. " numbered items, "**bold**", "`code`" (shown in the mono font),
// [text](page) jumps to page.md (an http link is shown as text), "---" rule, and
// indented / fenced code blocks (mono, not wrapped).
#include <fstream>
#include <sstream>

#include "ui/windows.hpp"

namespace afeui::ui {

namespace {

struct Span {
    std::string text, link;   // link: help page, "" plain
    bool bold = false, mono = false;
};

struct Block {
    enum class Kind { Heading, Para, Bullet, Number, Code, Rule } kind = Kind::Para;
    int level = 0;        // heading level / item number
    std::vector<Span> spans;
    std::string code;     // Code: the lines
};

std::vector<Span> parse_inline(const std::string& s) {
    std::vector<Span> out;
    Span cur;
    bool bold = false;
    auto flush = [&] {
        if (!cur.text.empty()) out.push_back(cur);
        cur = Span{};
        cur.bold = bold;
    };
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s.compare(i, 2, "**") == 0) {
            flush();
            bold = !bold;
            cur.bold = bold;
            ++i;
        } else if (s[i] == '`') {
            auto e = s.find('`', i + 1);
            if (e == std::string::npos) {
                cur.text += s[i];
                continue;
            }
            flush();
            Span c;
            c.text = s.substr(i + 1, e - i - 1);
            c.mono = true;
            out.push_back(c);
            i = e;
        } else if (s[i] == '[') {
            auto m = s.find("](", i);
            auto e = m == std::string::npos ? m : s.find(')', m);
            if (e == std::string::npos) {
                cur.text += s[i];
                continue;
            }
            flush();
            Span l;
            l.text = s.substr(i + 1, m - i - 1);
            l.link = s.substr(m + 2, e - m - 2);
            l.bold = bold;
            if (l.link.rfind("http", 0) == 0) l.link.clear();
            if (l.link.size() > 3 && l.link.compare(l.link.size() - 3, 3, ".md") == 0) l.link.resize(l.link.size() - 3);
            out.push_back(l);
            i = e;
        } else {
            cur.text += s[i];
        }
    }
    flush();
    return out;
}

std::vector<Block> parse(const std::string& md) {
    std::vector<Block> out;
    std::istringstream in(md);
    std::string line, para;
    bool fence = false;
    Block code;
    code.kind = Block::Kind::Code;
    auto end_para = [&] {
        if (!para.empty()) {
            Block b;
            b.spans = parse_inline(para);
            out.push_back(b);
            para.clear();
        }
    };
    auto end_code = [&] {
        if (!code.code.empty()) {
            while (!code.code.empty() && code.code.back() == '\n') code.code.pop_back();
            out.push_back(code);
            code.code.clear();
        }
    };
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.rfind("```", 0) == 0) {
            end_para();
            if (fence) end_code();
            fence = !fence;
            continue;
        }
        if (fence) {
            code.code += line + "\n";
            continue;
        }
        if (line.rfind("    ", 0) == 0 && para.empty()) {
            code.code += line.substr(4) + "\n";
            continue;
        }
        end_code();
        std::string t = line;
        t.erase(0, t.find_first_not_of(' '));
        if (t.empty()) {
            end_para();
            continue;
        }
        if (t[0] == '#') {
            end_para();
            Block b;
            b.kind = Block::Kind::Heading;
            while (b.level < static_cast<int>(t.size()) && t[static_cast<std::size_t>(b.level)] == '#') ++b.level;
            b.spans = parse_inline(t.substr(t.find_first_not_of("# ")));
            out.push_back(b);
        } else if (t == "---" || t == "***") {
            end_para();
            Block b;
            b.kind = Block::Kind::Rule;
            out.push_back(b);
        } else if (t.rfind("- ", 0) == 0 || t.rfind("* ", 0) == 0) {
            end_para();
            Block b;
            b.kind = Block::Kind::Bullet;
            b.spans = parse_inline(t.substr(2));
            out.push_back(b);
        } else if (std::isdigit(static_cast<unsigned char>(t[0])) && t.find(". ") != std::string::npos &&
                   t.find_first_not_of("0123456789") == t.find(". ")) {
            end_para();
            Block b;
            b.kind = Block::Kind::Number;
            b.level = std::atoi(t.c_str());
            b.spans = parse_inline(t.substr(t.find(". ") + 2));
            out.push_back(b);
        } else if (!out.empty() && para.empty() && line.rfind("  ", 0) == 0 &&
                   (out.back().kind == Block::Kind::Bullet || out.back().kind == Block::Kind::Number)) {
            // continuation of a list item
            auto more = parse_inline(" " + t);
            out.back().spans.insert(out.back().spans.end(), more.begin(), more.end());
        } else {
            para += (para.empty() ? "" : " ") + t;
        }
    }
    end_para();
    end_code();
    return out;
}

// word-wrapped spans; returns the page of a clicked link ("" none)
std::string flow(const std::vector<Span>& spans, float x0, float right) {
    std::string go;
    const skin::Palette& p = skin::pal();
    ImU32 link_col = skin::kind() == skin::Kind::Win311 ? IM_COL32(0, 128, 0, 255) : p.accent_ok;
    float space = ImGui::CalcTextSize(" ").x;
    bool line_start = true, sp = false;   // sp: a space before the next word (also across spans)
    int n = 0;
    for (const auto& s : spans) {
        ImFont* f = s.mono ? skin::fonts().mono : s.bold ? skin::fonts().bold : nullptr;
        if (f) ImGui::PushFont(f);
        std::size_t a = 0;
        while (a < s.text.size()) {
            std::size_t b = s.text.find(' ', a);
            if (b == std::string::npos) b = s.text.size();
            if (b == a) {
                ++a;
                sp = true;
                continue;
            }
            std::string w = s.text.substr(a, b - a);
            float ww = ImGui::CalcTextSize(w.c_str()).x;
            if (!line_start) {
                // a space before the word unless it continues the previous word directly ("**x**,")
                ImGui::SameLine(0, sp ? space : 0.0f);
                if (ImGui::GetCursorScreenPos().x + ww > right) {
                    ImGui::NewLine();
                    ImGui::SetCursorScreenPos(ImVec2(x0, ImGui::GetCursorScreenPos().y));
                }
            }
            line_start = false;
            sp = false;
            if (!s.link.empty()) {
                ImGui::PushID(n++);
                ImVec2 at = ImGui::GetCursorScreenPos();
                ImGui::PushStyleColor(ImGuiCol_Text, link_col);
                ImGui::TextUnformatted(w.c_str());
                ImGui::PopStyleColor();
                ImVec2 sz = ImGui::GetItemRectSize();
                ImGui::GetWindowDrawList()->AddLine(ImVec2(at.x, at.y + sz.y - 1), ImVec2(at.x + sz.x, at.y + sz.y - 1), link_col, skin::px(1));
                if (ImGui::IsItemHovered()) {
                    ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                    if (ImGui::IsItemClicked()) go = s.link;
                }
                ImGui::PopID();
            } else {
                ImGui::TextUnformatted(w.c_str());
            }
            a = b;
        }
        if (f) ImGui::PopFont();
    }
    if (line_start) ImGui::NewLine();
    return go;
}

class HelpWindow : public Window {
public:
    explicit HelpWindow(std::string page) : Window("help", "") { go(page); }
    std::string title() const override { return tr("help.title") + (heading_.empty() ? "" : " - " + heading_); }
    ImVec2 default_size() const override { return ImVec2(skin::px(560), skin::px(460)); }
    skin::Icon icon() const override { return skin::Icon::Log; }

    void go(const std::string& page) {
        if (!page_.empty() && page != page_) back_.push_back(page_);
        page_ = page;
        loaded_lang_.clear();
        scroll_top_ = true;
    }

    void body(App& app) override {
        (void)app;
        auto lang = afe::current_lang();
        if (loaded_lang_ != lang->code) load(*lang);
        if (skin::Button(tr("help.contents").c_str(), ImVec2(0, 0), false, page_ != "index")) go("index");
        ImGui::SameLine();
        if (skin::Button(tr("help.back").c_str(), ImVec2(0, 0), false, !back_.empty())) {
            page_ = back_.back();
            back_.pop_back();
            loaded_lang_.clear();
            scroll_top_ = true;
        }
        ImGui::Separator();
        ImGui::BeginChild("##page", ImVec2(0, 0), ImGuiChildFlags_None, 0);
        if (scroll_top_) {
            ImGui::SetScrollY(0);
            scroll_top_ = false;
        }
        std::string jump;
        float pad = skin::px(6);
        ImGui::SetCursorPos(ImVec2(ImGui::GetCursorPosX() + pad, ImGui::GetCursorPosY() + pad));
        float x0 = ImGui::GetCursorScreenPos().x;
        float right = x0 + ImGui::GetContentRegionAvail().x - pad;
        if (blocks_.empty()) ImGui::TextUnformatted(tr("help.no_page", {page_}).c_str());
        for (std::size_t i = 0; i < blocks_.size(); ++i) {
            const Block& b = blocks_[i];
            ImGui::PushID(static_cast<int>(i));
            ImGui::SetCursorScreenPos(ImVec2(x0, ImGui::GetCursorScreenPos().y));
            std::string g;
            switch (b.kind) {
            case Block::Kind::Heading: {
                if (i) ImGui::Dummy(ImVec2(0, skin::px(b.level == 1 ? 2.0f : 6.0f)));
                ImGui::SetCursorScreenPos(ImVec2(x0, ImGui::GetCursorScreenPos().y));
                ImGui::PushFont(skin::fonts().bold);
                g = flow(b.spans, x0, right);
                ImGui::PopFont();
                if (b.level == 1) ImGui::Separator();
                break;
            }
            case Block::Kind::Para:
                g = flow(b.spans, x0, right);
                ImGui::Dummy(ImVec2(0, skin::px(3)));
                break;
            case Block::Kind::Bullet:
            case Block::Kind::Number: {
                std::string mark = b.kind == Block::Kind::Bullet ? "\xe2\x80\xa2" : std::to_string(b.level) + ".";
                ImGui::TextUnformatted(mark.c_str());
                float ind = x0 + ImGui::GetFontSize() * 1.4f;
                ImGui::SameLine();
                ImGui::SetCursorScreenPos(ImVec2(ind, ImGui::GetCursorScreenPos().y));
                g = flow(b.spans, ind, right);
                break;
            }
            case Block::Kind::Code:
                ImGui::PushFont(skin::fonts().mono);
                ImGui::SetCursorScreenPos(ImVec2(x0 + skin::px(12), ImGui::GetCursorScreenPos().y));
                ImGui::TextUnformatted(b.code.c_str());
                ImGui::PopFont();
                ImGui::Dummy(ImVec2(0, skin::px(3)));
                break;
            case Block::Kind::Rule:
                ImGui::Separator();
                break;
            }
            if (!g.empty()) jump = g;
            ImGui::PopID();
        }
        ImGui::EndChild();
        if (!jump.empty()) go(jump);
    }

private:
    std::string page_, loaded_lang_, heading_;
    std::vector<std::string> back_;
    std::vector<Block> blocks_;
    bool scroll_top_ = true;

    void load(const afe::Lang& lang) {
        loaded_lang_ = lang.code;
        blocks_.clear();
        heading_.clear();
        std::string path = lang.help_file(page_);
        if (path.empty()) return;
        std::ifstream f(path, std::ios::binary);
        std::stringstream ss;
        ss << f.rdbuf();
        blocks_ = parse(ss.str());
        for (const auto& b : blocks_)
            if (b.kind == Block::Kind::Heading) {
                for (const auto& s : b.spans) heading_ += s.text;
                break;
            }
    }
};

}  // namespace

std::unique_ptr<Window> make_help(const std::string& page) { return std::make_unique<HelpWindow>(page); }

void help_go(Window* w, const std::string& page) {
    if (auto* h = dynamic_cast<HelpWindow*>(w)) h->go(page);
}

}  // namespace afeui::ui

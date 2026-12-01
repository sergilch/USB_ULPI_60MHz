// capture.cpp - capture viewer (X6) with the decoder (X5), the comparison against the
// expected packet (X7), the digital eye / jitter histogram (X12) and the interleave skew.
// Tracks: RX_OUT (interleaved master / slave samples), SQUELCH_A, DISC_A, and the decoded
// packets as labels; zoom and pan with the mouse, two cursors with delta t, error markers.
#include <algorithm>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <memory>

#include "afe/rxdecode.hpp"
#include "afe/usb.hpp"
#include "implot.h"
#include "ui/windows.hpp"

namespace afeui::ui {

namespace {

struct Track {
    std::vector<double> t, v;   // points where the value changes (stairs)
};

Track edges(const std::vector<std::uint8_t>& bits, double dt, double offset) {
    Track tr;
    for (std::size_t i = 0; i < bits.size(); ++i)
        if (i == 0 || bits[i] != bits[i - 1]) {
            tr.t.push_back(static_cast<double>(i) * dt);
            tr.v.push_back(offset + (bits[i] ? 1.0 : 0.0));
        }
    if (!bits.empty()) {
        tr.t.push_back(static_cast<double>(bits.size()) * dt);
        tr.v.push_back(offset + (bits.back() ? 1.0 : 0.0));
    }
    return tr;
}

class CaptureWindow : public Window {
public:
    CaptureWindow(const std::string& rl, std::vector<std::uint32_t> words, const afe::Json& meta, std::string name, int seq)
        : Window("capture:" + std::to_string(seq), rl), words_(std::move(words)), name_(std::move(name)) {
        if (meta.is_object())
            for (const auto& [k, v] : meta.as_object()) meta_.emplace_back(k, v.is_string() ? v.as_string() : afe::jsonable_text(v));
        analyse();
    }
    std::string title() const override { return (role.empty() ? "" : role + ": ") + "Capture " + name_; }
    skin::Icon icon() const override { return skin::Icon::Capture; }
    ImVec2 default_size() const override { return ImVec2(skin::px(760), skin::px(560)); }

    void body(App& app) override {
        ImGui::TextUnformatted(fmt("%zu words, %.1f us, trigger %s, pre %s, taps M %s / S %s", words_.size(),
                                   static_cast<double>(n_samples_) * afe::rxdecode::SAMPLE_NS / 1e3,
                                   afe::rxdecode::meta_get(meta_, "trig", "?").c_str(), afe::rxdecode::meta_get(meta_, "pre", "?").c_str(),
                                   afe::rxdecode::meta_get(meta_, "tap_m", "?").c_str(), afe::rxdecode::meta_get(meta_, "tap_s", "?").c_str())
                                   .c_str());
        ImGui::SameLine();
        if (skin::Radio("HS", !fsls_)) {
            fsls_ = false;
            analyse();
        }
        ImGui::SameLine();
        if (skin::Radio("FS", fsls_)) {
            fsls_ = true;
            analyse();
        }
        ImGui::SameLine();
        expect_ui(app);
        ImGui::SameLine();
        if (skin::Button("Save...")) {
            auto w = words_;
            auto m = meta_;
            App* ap = &app;
            app.ask_path("Save capture", app.capture_dir() + "/capture.txt", [ap, w, m](const std::string& path) {
                try {
                    afe::rxdecode::save(path, w, m);
                } catch (const std::exception& e) {
                    ap->message("Save capture", e.what(), skin::DlgIcon::Warn);
                }
            });
        }
        // ---- summary line: X5 / X7 / X-1 skew
        const skin::Palette& p = skin::pal();
        int good = static_cast<int>(std::count_if(packets_.begin(), packets_.end(), [](const auto& k) { return afe::rxdecode::good(k); }));
        ImGui::TextUnformatted(fmt("%zu packets, %d decoded ok", packets_.size(), good).c_str());
        if (cmp_) {
            ImGui::SameLine(0, skin::px(16));
            bool ok = cmp_->bit_errors == 0 && cmp_->decoded == cmp_->found && cmp_->found > 0;
            ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(ok ? p.accent_ok : p.accent_bad), "vs %s: %d found, %d decoded, %d bit errors",
                               exp_name_.c_str(), cmp_->found, cmp_->decoded, cmp_->bit_errors);
        }
        if (inter_.skew_ps) {
            ImGui::SameLine(0, skin::px(16));
            ImGui::TextUnformatted(fmt("skew %.0f ps", *inter_.skew_ps).c_str());
        }
        if (ImGui::BeginTabBar("##cap")) {
            if (ImGui::BeginTabItem("Waveform (X6)")) {
                waveform();
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem(fmt("Packets (%zu)", packets_.size()).c_str())) {
                packets();
                ImGui::EndTabItem();
            }
            if (!fsls_ && ImGui::BeginTabItem("Digital eye (X12)")) {
                eye();
                ImGui::EndTabItem();
            }
            ImGui::EndTabBar();
        }
    }

private:
    void analyse() {
        auto strm = afe::rxdecode::streams(words_);
        n_samples_ = strm.x.size();
        double dt = afe::rxdecode::SAMPLE_NS;
        tracks_.clear();
        tracks_.push_back(edges(strm.x, dt, 4.0));
        // squelch / disc are sampled at half the rate
        double dts = strm.sq.empty() ? dt : dt * static_cast<double>(strm.x.size()) / static_cast<double>(strm.sq.size());
        tracks_.push_back(edges(strm.sq, dts, 2.0));
        tracks_.push_back(edges(strm.dc, dts, 0.0));
        try {
            packets_ = fsls_ ? afe::rxdecode::analyse_fsls(words_, meta_, "FS") : afe::rxdecode::analyse(words_, meta_);
        } catch (const std::exception& e) {
            packets_.clear();
            error_ = e.what();
        }
        cmp_.reset();
        // X7: Test_Packet is an HS pattern; a user buffer or a file is compared at either rate
        if (exp_src_ == 0 && !fsls_) cmp_ = afe::rxdecode::compare(packets_, {afe::usb::test_packet()});
        else if (exp_src_ > 0 && !expected_.empty()) cmp_ = afe::rxdecode::compare(packets_, expected_);
        try {
            inter_ = afe::rxdecode::interleave(words_, meta_);
            eye_ = afe::rxdecode::digital_eye(words_, meta_);
        } catch (const std::exception&) {
        }
        c1_ = 0;
        c2_ = static_cast<double>(n_samples_) * dt * 0.1;
    }

    void waveform() {
        ImGui::TextUnformatted(fmt("cursor 1 %.2f ns   cursor 2 %.2f ns   delta %.2f ns (%.2f HS bits)", c1_, c2_, c2_ - c1_,
                                   (c2_ - c1_) / (1e3 / 480.0)).c_str());
        if (!error_.empty()) ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(skin::pal().accent_bad), "%s", error_.c_str());
        if (ImPlot::BeginPlot("##wave", ImVec2(-1, -1), ImPlotFlags_NoMenus | ImPlotFlags_NoLegend)) {
            static const double ticks[] = {0.5, 2.5, 4.5};
            static const char* labels[] = {"DISC_A", "SQUELCH_A", "RX_OUT"};
            ImPlot::SetupAxes("t (ns)", nullptr, 0, ImPlotAxisFlags_Lock | ImPlotAxisFlags_NoGridLines);
            ImPlot::SetupAxisTicks(ImAxis_Y1, ticks, 3, labels);
            ImPlot::SetupAxisLimits(ImAxis_Y1, -0.5, 6.0, ImPlotCond_Always);
            double total = static_cast<double>(n_samples_) * afe::rxdecode::SAMPLE_NS;
            double x0 = 0, x1 = total;
            if (!packets_.empty() && !zoomed_) {   // start on the first packet
                x0 = std::max(0.0, packets_.front().t_ns - 20);
                x1 = std::min(total, x0 + 400);
            }
            ImPlot::SetupAxisLimits(ImAxis_X1, x0, x1, zoomed_ ? ImPlotCond_Once : ImPlotCond_Always);
            ImPlot::SetupAxisLimitsConstraints(ImAxis_X1, 0, total);
            zoomed_ = true;
            const ImU32 cols[] = {IM_COL32(0, 0, 160, 255), IM_COL32(0, 128, 0, 255), IM_COL32(160, 0, 0, 255)};
            for (std::size_t k = 0; k < tracks_.size(); ++k) {
                const auto& tr = tracks_[k];
                ImPlot::PlotStairs(fmt("##t%zu", k).c_str(), tr.t.data(), tr.v.data(), static_cast<int>(tr.t.size()), plot_spec(cols[k]));
            }
            // packets: label at the start, red marker on errors
            for (std::size_t i = 0; i < packets_.size(); ++i) {
                const auto& k = packets_[i];
                bool ok = afe::rxdecode::good(k);
                ImVec4 c = ImGui::ColorConvertU32ToFloat4(ok ? skin::pal().accent_ok : skin::pal().accent_bad);
                ImPlot::Annotation(k.t_ns, 5.6, c, ImVec2(0, 0), false, "%s %s", k.pid.value_or("?").c_str(), ok ? "" : k.status.c_str());
                if (!ok) ImPlot::TagX(k.t_ns, c, "err");
            }
            ImPlot::DragLineX(1, &c1_, ImVec4(0.5f, 0, 0.5f, 1), skin::px(1));
            ImPlot::DragLineX(2, &c2_, ImVec4(0, 0.5f, 0.5f, 1), skin::px(1));
            ImPlot::EndPlot();
        }
    }

    void packets() {
        if (cmp_) {
            ImGui::TextUnformatted(fmt("X7 against %s: expected %d, found %d, decoded %d, in order %s, bit errors %d", exp_name_.c_str(), cmp_->expected,
                                       cmp_->found, cmp_->decoded, cmp_->in_order ? "yes" : "no", cmp_->bit_errors).c_str());
        }
        ImGui::PushFont(skin::fonts().mono);
        if (ImGui::BeginTable("##pk", 7, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders | ImGuiTableFlags_ScrollY, ImGui::GetContentRegionAvail())) {
            ImGui::TableSetupScrollFreeze(0, 1);
            for (const char* h : {"#", "t (ns)", "bits", "PID", "status", "t_on/off ns", "bytes"}) ImGui::TableSetupColumn(h);
            ImGui::TableHeadersRow();
            for (std::size_t i = 0; i < packets_.size(); ++i) {
                const auto& k = packets_[i];
                ImGui::TableNextRow();
                if (!afe::rxdecode::good(k)) ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, IM_COL32(255, 200, 200, 255));
                ImGui::TableNextColumn();
                ImGui::Text("%zu", i);
                ImGui::TableNextColumn();
                ImGui::Text("%.1f", k.t_ns);
                ImGui::TableNextColumn();
                ImGui::Text("%d", k.bits);
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(k.pid.value_or("-").c_str());
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(k.status.c_str());
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(((k.t_on_ns ? fmt("%.0f", *k.t_on_ns) : std::string("-")) + "/" + (k.t_off_ns ? fmt("%.0f", *k.t_off_ns) : std::string("-"))).c_str());
                ImGui::TableNextColumn();
                std::string h;
                if (k.bytes)
                    for (std::size_t j = 0; j < k.bytes->size() && j < 24; ++j) h += hex((*k.bytes)[j], 2) + " ";
                if (k.bytes && k.bytes->size() > 24) h += "...";
                ImGui::TextUnformatted(h.c_str());
            }
            ImGui::EndTable();
        }
        ImGui::PopFont();
    }

    void eye() {
        ImGui::TextUnformatted(fmt("%d edges, UI %.1f ps, peak-peak %s ps, rms %s ps", eye_.edges, eye_.ui_ps,
                                   eye_.pp_ps ? fmt("%.0f", *eye_.pp_ps).c_str() : "-", eye_.rms_ps ? fmt("%.1f", *eye_.rms_ps).c_str() : "-")
                                   .c_str());
        if (inter_.odd_fraction)
            ImGui::TextUnformatted(fmt("interleave: odd fraction %.3f, skew %s ps, TAP_S estimate %s", *inter_.odd_fraction,
                                       inter_.skew_ps ? fmt("%.0f", *inter_.skew_ps).c_str() : "-",
                                       inter_.tap_s_estimate ? fmt("%.1f", *inter_.tap_s_estimate).c_str() : "-").c_str());
        if (eye_.hist.empty()) return;
        std::vector<double> x, y;
        double bins = static_cast<double>(eye_.hist.size());
        for (std::size_t i = 0; i < eye_.hist.size(); ++i) {
            x.push_back((static_cast<double>(i) + 0.5) / bins * eye_.ui_ps);
            y.push_back(eye_.hist[i]);
        }
        if (ImPlot::BeginPlot("Edge positions in the UI", ImVec2(-1, -1), ImPlotFlags_NoMenus | ImPlotFlags_NoLegend)) {
            ImPlot::SetupAxes("ps in the UI", "edges", ImPlotAxisFlags_AutoFit, ImPlotAxisFlags_AutoFit);
            ImPlot::PlotBars("edges", x.data(), y.data(), static_cast<int>(x.size()), eye_.ui_ps / bins * 0.9, plot_spec());
            ImPlot::EndPlot();
        }
    }

    std::vector<std::uint32_t> words_;
    afe::rxdecode::Meta meta_;
    std::string name_, error_;
    bool fsls_ = false, zoomed_ = false;
    std::size_t n_samples_ = 0;
    std::vector<Track> tracks_;
    std::vector<afe::rxdecode::Packet> packets_;
    std::optional<afe::rxdecode::Comparison> cmp_;
    // X7 expectation: 0 Test_Packet, 1 TX buffer of board A, 2 of board B, 3 a file, 4 none
    int exp_src_ = 0;
    std::string exp_name_ = "Test_Packet";
    std::vector<afe::usb::Bytes> expected_;
    std::shared_ptr<std::pair<std::string, std::vector<afe::usb::Bytes>>> exp_file_;   // filled by the file dialog

    void expect_ui(App& app) {
        static const char* names[] = {"Test_Packet", "TX buffer A", "TX buffer B", "file...", "none"};
        if (exp_file_ && !exp_file_->first.empty()) {   // a file was chosen (the dialog may answer later)
            exp_src_ = 3;
            exp_name_ = exp_file_->first;
            expected_ = std::move(exp_file_->second);
            exp_file_.reset();
            analyse();
        }
        ImGui::SetNextItemWidth(skin::px(130));
        if (!ImGui::BeginCombo("expect", exp_src_ == 3 ? exp_name_.c_str() : names[exp_src_])) return;
        for (int i = 0; i < 5; ++i) {
            if (!skin::Selectable(names[i], i == exp_src_)) continue;
            if (i == 1 || i == 2) {
                const auto& buf = app.snapshot(i == 1 ? "A" : "B").tx_buffer;
                if (buf.empty()) {
                    app.message("X7 compare", fmt("Board %s has no user buffer loaded in this session (packet editor, T2).", i == 1 ? "A" : "B"),
                                skin::DlgIcon::Info);
                    continue;
                }
                expected_ = {afe::usb::Bytes(buf.begin(), buf.end())};
                exp_name_ = fmt("TX buffer %s", i == 1 ? "A" : "B");
            } else if (i == 3) {
                // one packet per line as hex bytes (PID .. CRC); '#' starts a comment
                auto slot = std::make_shared<std::pair<std::string, std::vector<afe::usb::Bytes>>>();
                exp_file_ = slot;
                App* ap = &app;
                app.ask_path("Open expected packets", app.opt.outdir + "/expected.txt", [slot, ap](const std::string& path) {
                    std::ifstream f(path);
                    std::vector<afe::usb::Bytes> pk;
                    for (std::string line; std::getline(f, line);) {
                        line = line.substr(0, line.find('#'));
                        line.erase(std::remove_if(line.begin(), line.end(), [](char ch) { return std::isspace(static_cast<unsigned char>(ch)); }),
                                   line.end());
                        if (line.empty()) continue;
                        try {
                            pk.push_back(afe::from_hex(line));
                        } catch (const std::exception& e) {
                            ap->message("X7 compare", path + ": " + e.what(), skin::DlgIcon::Warn);
                            return;
                        }
                    }
                    if (pk.empty()) {
                        ap->message("X7 compare", "No packets in " + path, skin::DlgIcon::Warn);
                        return;
                    }
                    slot->second = std::move(pk);
                    slot->first = std::filesystem::path(path).filename().string();
                });
                continue;
            } else {
                expected_.clear();
                exp_name_ = names[i];
            }
            exp_src_ = i;
            analyse();
        }
        ImGui::EndCombo();
    }
    afe::rxdecode::Interleave inter_{};
    afe::rxdecode::Eye eye_{};
    double c1_ = 0, c2_ = 0;
};

}  // namespace

std::unique_ptr<Window> make_capture(const std::string& role, const std::vector<std::uint32_t>& words, const afe::Json& meta,
                                     const std::string& name, int seq) {
    return std::make_unique<CaptureWindow>(role, words, meta, name, seq);
}

}  // namespace afeui::ui

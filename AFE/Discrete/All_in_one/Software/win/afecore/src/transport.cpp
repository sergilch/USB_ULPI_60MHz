// transport.cpp - clocks, emulator / record / replay transports (serial and TCP: serial.cpp, tcp.cpp)
#include "afe/transport.hpp"

#include <chrono>
#include <thread>

namespace afe {

double RealClock::now() const {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

void RealClock::sleep(double dt) {
    if (dt > 0) std::this_thread::sleep_for(std::chrono::duration<double>(dt));
}

// ---------------------------------------------------------------- emulator
EmulatorTransport::EmulatorTransport(ByteDevice& dev, double baud, double usb_latency_,
                                     std::shared_ptr<VirtualClock> clock)
    : usb_latency(usb_latency_), dev_(dev), baud_(baud),
      clock_(clock ? std::move(clock) : std::make_shared<VirtualClock>()) {
    dev_.attach_clock(*clock_);
}

void EmulatorTransport::write(const Bytes& data) {
    if (!connected) throw TransportError(name() + ": adapter unplugged");
    double bt = byte_time(baud_);
    double t = clock_->now();
    for (auto b : data) {
        t += bt;   // the byte has fully arrived at the FPGA
        for (const auto& item : dev_.rx_byte(b, t)) rxq_.push_back(item);
    }
    clock_->advance_to(t);
}

Bytes EmulatorTransport::read(std::size_t n, double timeout) {
    if (!connected) throw TransportError(name() + ": adapter unplugged");
    double deadline = clock_->now() + timeout;
    for (const auto& item : dev_.take_output()) rxq_.push_back(item);
    Bytes out;
    bool any = false;
    double last = 0.0;
    while (!rxq_.empty() && out.size() < n && rxq_.front().first + usb_latency <= deadline) {
        auto [t, b] = rxq_.front();
        rxq_.pop_front();
        out.push_back(b);
        last = t + usb_latency;
        any = true;
    }
    if (out.size() < n)
        clock_->advance_to(deadline);
    else if (any)
        clock_->advance_to(last);
    dev_.advance(clock_->now());
    return out;
}

void EmulatorTransport::flush_input() {
    dev_.advance(clock_->now());
    dev_.take_output();
    rxq_.clear();
}

// ---------------------------------------------------------------- recording
RecordingTransport::RecordingTransport(Transport& inner) : inner_(inner), clock_(*this) {}

void RecordingTransport::RecClock::sleep(double dt) {
    r_.events_.push_back(Json(Json::Array{Json("s"), Json(dt)}));
    r_.inner_.clock().sleep(dt);
}

void RecordingTransport::write(const Bytes& data) {
    events_.push_back(Json(Json::Array{Json("w"), Json(to_hex(data))}));   // recorded even if the write fails
    inner_.write(data);
    events_.as_array().back().push_back(Json(inner_.clock().now()));
}

Bytes RecordingTransport::read(std::size_t n, double timeout) {
    Bytes got = inner_.read(n, timeout);
    events_.push_back(Json(Json::Array{Json("r"), Json(static_cast<long long>(n)), Json(to_hex(got)),
                                       Json(inner_.clock().now())}));
    return got;
}

void RecordingTransport::flush_input() {
    inner_.flush_input();
    events_.push_back(Json(Json::Array{Json("f"), Json(inner_.clock().now())}));
}

Json RecordingTransport::transcript(const Json& meta) const {
    Json j = Json::object();
    j["version"] = 2;
    j["meta"] = meta;
    j["baud"] = inner_.baud();
    j["events"] = events_;
    return j;
}

void RecordingTransport::save(const std::string& path, const Json& meta) const { transcript(meta).save(path, 0); }

// ---------------------------------------------------------------- replay
ReplayTransport::ReplayTransport(const Json& transcript, std::shared_ptr<VirtualClock> clock)
    : clock_(clock ? std::move(clock) : std::make_shared<VirtualClock>()) {
    baud_ = transcript.get_double("baud", 921600.0);
    if (const Json* m = transcript.find("meta")) meta_ = *m;
    for (const auto& e : transcript["events"].as_array()) {
        const std::string& k = e[0].as_string();
        if (k == "s") continue;
        if (k == "o") {
            answers_.push_back(e);
            continue;
        }
        events_.push_back(e);
    }
}

const Json& ReplayTransport::next(const char* kind) {
    if (pos_ >= events_.size()) throw ReplayMismatch(std::string("transcript ended, ") + kind + " expected");
    const Json& e = events_[pos_];
    if (e[0].as_string() != kind)
        throw ReplayMismatch("event " + std::to_string(pos_) + ": " + e[0].as_string() + " in the transcript, " +
                             kind + " now");
    ++pos_;
    return e;
}

void ReplayTransport::sync_time(const Json& e, std::size_t idx) {
    if (e.size() > idx && e[idx].is_number()) clock_->advance_to(e[idx].as_double());
}

void ReplayTransport::write(const Bytes& data) {
    const Json& e = next("w");
    std::string h = to_hex(data);
    if (e[1].as_string() != h)
        throw ReplayMismatch("event " + std::to_string(pos_ - 1) + ": wrote " + h + ", transcript has " +
                             e[1].as_string());
    sync_time(e, 2);
}

Bytes ReplayTransport::read(std::size_t n, double) {
    const Json& e = next("r");
    if (static_cast<std::size_t>(e[1].as_int()) != n)
        throw ReplayMismatch("event " + std::to_string(pos_ - 1) + ": read " + std::to_string(n) +
                             " bytes, transcript read " + std::to_string(e[1].as_int()));
    sync_time(e, 3);
    return from_hex(e[2].as_string());
}

void ReplayTransport::flush_input() {
    const Json& e = next("f");
    sync_time(e, 1);
}

}  // namespace afe

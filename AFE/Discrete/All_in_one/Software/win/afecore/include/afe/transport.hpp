// transport.hpp - byte transports to one board (SOFTWARE_PLAN.md 4.1), port of
// proto/afebench/transport.py.  Every transport offers:
//
//     t.write(data)              send bytes (a whole frame or batch per call)
//     t.read(n, timeout)         up to n bytes; fewer if the timeout expires
//     t.flush_input()            drop received bytes not read yet
//     t.clock().now() / sleep()  real time, or virtual time for the emulator
//
// SerialTransport    COM port (Win32 overlapped I/O) / tty (POSIX termios)
// EmulatorTransport  an in-process ByteDevice (afe::emu::AioBoard) on a virtual clock
// TcpTransport       raw byte stream over TCP (the Python serve-emu, a remote bench)
// RecordingTransport wraps another one and records a transcript (golden data)
// ReplayTransport    plays a transcript back and checks that the writes match
#pragma once
#include <cstdint>
#include <deque>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "afe/json.hpp"

namespace afe {

using Bytes = std::vector<std::uint8_t>;

inline double byte_time(double baud) { return 10.0 / baud; }   // 8N1

class Clock {
public:
    virtual ~Clock() = default;
    virtual double now() const = 0;
    virtual void sleep(double dt) = 0;
    virtual bool is_virtual() const = 0;
};

class RealClock : public Clock {
public:
    double now() const override;
    void sleep(double dt) override;
    bool is_virtual() const override { return false; }
};

class VirtualClock : public Clock {
public:
    explicit VirtualClock(double t0 = 0.0) : t_(t0) {}
    double now() const override { return t_; }
    void sleep(double dt) override { if (dt > 0) t_ += dt; }
    void advance_to(double t) { if (t > t_) t_ = t; }
    bool is_virtual() const override { return true; }

private:
    double t_;
};

class TransportError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

class Transport {
public:
    virtual ~Transport() = default;
    virtual void write(const Bytes& data) = 0;
    virtual Bytes read(std::size_t n, double timeout) = 0;
    virtual void flush_input() {}
    virtual void close() {}
    virtual Clock& clock() = 0;
    virtual std::string name() const = 0;
    virtual double baud() const { return 921600.0; }
};

// ---------------------------------------------------------------- emulator
// A board model behind a UART: bytes in at time t, (t_arrival, byte) out.
class ByteDevice {
public:
    using Reply = std::vector<std::pair<double, std::uint8_t>>;
    virtual ~ByteDevice() = default;
    virtual Reply rx_byte(std::uint8_t b, double t) = 0;
    virtual void advance(double t) = 0;
    virtual Reply take_output() { return {}; }
    virtual void attach_clock(Clock&) {}   // board-side actions (switches) use the transport's time
    virtual std::string device_name() const { return "board"; }
};

class EmulatorTransport : public Transport {
public:
    // clock: shared virtual clock (two boards on one cable); null: an own one
    EmulatorTransport(ByteDevice& dev, double baud = 921600.0, double usb_latency = 0.0,
                      std::shared_ptr<VirtualClock> clock = nullptr);
    void write(const Bytes& data) override;
    Bytes read(std::size_t n, double timeout) override;
    void flush_input() override;
    Clock& clock() override { return *clock_; }
    std::shared_ptr<VirtualClock> virtual_clock() const { return clock_; }
    std::string name() const override { return "emulator:" + dev_.device_name(); }
    double baud() const override { return baud_; }
    ByteDevice& device() { return dev_; }
    bool connected = true;
    double usb_latency;

private:
    ByteDevice& dev_;
    double baud_;
    std::shared_ptr<VirtualClock> clock_;
    std::deque<std::pair<double, std::uint8_t>> rxq_;
};

// ---------------------------------------------------------------- serial
class SerialTransport : public Transport {
public:
    SerialTransport(const std::string& port, double baud = 921600.0);   // throws TransportError
    ~SerialTransport() override;
    SerialTransport(const SerialTransport&) = delete;
    SerialTransport& operator=(const SerialTransport&) = delete;
    void write(const Bytes& data) override;
    Bytes read(std::size_t n, double timeout) override;
    void flush_input() override;
    void close() override;
    Clock& clock() override { return clock_; }
    std::string name() const override { return port_; }
    double baud() const override { return baud_; }

private:
    std::string port_;
    double baud_;
    RealClock clock_;
#ifdef _WIN32
    void* h_ = nullptr;      // HANDLE
    void* ev_r_ = nullptr;   // overlapped events
    void* ev_w_ = nullptr;
#else
    int fd_ = -1;
#endif
};

// ---------------------------------------------------------------- TCP
class TcpTransport : public Transport {
public:
    TcpTransport(const std::string& host, int port, double baud = 921600.0);
    ~TcpTransport() override;
    TcpTransport(const TcpTransport&) = delete;
    TcpTransport& operator=(const TcpTransport&) = delete;
    void write(const Bytes& data) override;
    Bytes read(std::size_t n, double timeout) override;
    void flush_input() override;
    void close() override;
    Clock& clock() override { return clock_; }
    std::string name() const override { return name_; }
    double baud() const override { return baud_; }

private:
    std::string name_;
    double baud_;
    RealClock clock_;
    std::intptr_t sock_ = -1;
};

// ---------------------------------------------------------------- record / replay
// Transcript (version 2, same as the prototype):
//   {"version": 2, "meta": {...}, "baud": 921600, "events": [
//       ["w", hex, t], ["r", n, hex, t], ["f", t], ["s", dt], ["o", kind, answer] ...]}
// t = the clock after the event (version 1 transcripts have none).  "o" events are
// operator answers (session layer), skipped by the transport.
class RecordingTransport : public Transport {
public:
    explicit RecordingTransport(Transport& inner);
    void write(const Bytes& data) override;
    Bytes read(std::size_t n, double timeout) override;
    void flush_input() override;
    void close() override { inner_.close(); }
    Clock& clock() override { return clock_; }
    std::string name() const override { return "rec:" + inner_.name(); }
    double baud() const override { return inner_.baud(); }
    Json& events() { return events_; }
    void note(Json event) { events_.push_back(std::move(event)); }
    Json transcript(const Json& meta = Json::object()) const;
    void save(const std::string& path, const Json& meta = Json::object()) const;

private:
    class RecClock : public Clock {
    public:
        explicit RecClock(RecordingTransport& r) : r_(r) {}
        double now() const override { return r_.inner_.clock().now(); }
        void sleep(double dt) override;
        bool is_virtual() const override { return r_.inner_.clock().is_virtual(); }

    private:
        RecordingTransport& r_;
    };
    Transport& inner_;
    RecClock clock_;
    Json events_ = Json::array();
};

class ReplayMismatch : public std::logic_error {
public:
    using std::logic_error::logic_error;
};

class ReplayTransport : public Transport {
public:
    // clock: shared by the two boards of a bench replay (one virtual time, as recorded)
    explicit ReplayTransport(const Json& transcript, std::shared_ptr<VirtualClock> clock = nullptr);
    static ReplayTransport from_file(const std::string& path) { return ReplayTransport(Json::load(path)); }
    void write(const Bytes& data) override;
    Bytes read(std::size_t n, double timeout) override;
    void flush_input() override;
    Clock& clock() override { return *clock_; }
    std::string name() const override { return "replay"; }
    double baud() const override { return baud_; }
    bool done() const { return pos_ == events_.size(); }
    std::size_t position() const { return pos_; }
    const Json& meta() const { return meta_; }
    // operator answers ("o" events) in order, for the session layer
    const std::vector<Json>& operator_answers() const { return answers_; }

private:
    const Json& next(const char* kind);
    void sync_time(const Json& e, std::size_t idx);
    std::vector<Json> events_;
    std::vector<Json> answers_;
    Json meta_;
    std::size_t pos_ = 0;
    double baud_ = 921600.0;
    std::shared_ptr<VirtualClock> clock_;
};

}  // namespace afe

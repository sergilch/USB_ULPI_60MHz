// serial.cpp - SerialTransport: Win32 COM port with overlapped I/O (the target), or a
// POSIX tty with termios (Linux CI, pty tests).  8N1, no handshake, purge on open.
// One frame (or batch) = one write call, so a frame is never cut in the middle.
#include "afe/transport.hpp"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <termios.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <chrono>

namespace afe {

#ifdef _WIN32
// ================================================================= Win32
namespace {
std::string last_error() {
    DWORD e = GetLastError();
    char* msg = nullptr;
    FormatMessageA(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                   nullptr, e, 0, reinterpret_cast<LPSTR>(&msg), 0, nullptr);
    std::string s = msg ? msg : ("error " + std::to_string(e));
    if (msg) LocalFree(msg);
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
    return s;
}
}  // namespace

SerialTransport::SerialTransport(const std::string& port, double baud) : port_(port), baud_(baud) {
    std::string path = port.rfind("\\\\.\\", 0) == 0 ? port : "\\\\.\\" + port;
    HANDLE h = CreateFileA(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                           FILE_FLAG_OVERLAPPED, nullptr);
    if (h == INVALID_HANDLE_VALUE) throw TransportError(port + ": " + last_error());
    h_ = h;
    DCB dcb{};
    dcb.DCBlength = sizeof dcb;
    GetCommState(h, &dcb);
    dcb.BaudRate = static_cast<DWORD>(baud);
    dcb.ByteSize = 8;
    dcb.Parity = NOPARITY;
    dcb.StopBits = ONESTOPBIT;
    dcb.fBinary = TRUE;
    dcb.fParity = FALSE;
    dcb.fOutxCtsFlow = FALSE;
    dcb.fOutxDsrFlow = FALSE;
    dcb.fDtrControl = DTR_CONTROL_ENABLE;
    dcb.fRtsControl = RTS_CONTROL_ENABLE;
    dcb.fOutX = FALSE;
    dcb.fInX = FALSE;
    dcb.fAbortOnError = FALSE;
    if (!SetCommState(h, &dcb)) {
        std::string e = last_error();
        close();
        throw TransportError(port + ": cannot set " + std::to_string(static_cast<long>(baud)) + " Bd: " + e);
    }
    SetupComm(h, 65536, 4096);
    COMMTIMEOUTS to{};
    to.ReadIntervalTimeout = MAXDWORD;     // reads are bounded by the overlapped wait below
    to.WriteTotalTimeoutConstant = 1000;
    SetCommTimeouts(h, &to);
    PurgeComm(h, PURGE_RXCLEAR | PURGE_TXCLEAR | PURGE_RXABORT | PURGE_TXABORT);
    ev_r_ = CreateEventA(nullptr, TRUE, FALSE, nullptr);
    ev_w_ = CreateEventA(nullptr, TRUE, FALSE, nullptr);
}

SerialTransport::~SerialTransport() { close(); }

void SerialTransport::close() {
    if (h_) CloseHandle(static_cast<HANDLE>(h_));
    if (ev_r_) CloseHandle(static_cast<HANDLE>(ev_r_));
    if (ev_w_) CloseHandle(static_cast<HANDLE>(ev_w_));
    h_ = ev_r_ = ev_w_ = nullptr;
}

void SerialTransport::write(const Bytes& data) {
    if (!h_) throw TransportError(port_ + ": closed");
    OVERLAPPED ov{};
    ov.hEvent = static_cast<HANDLE>(ev_w_);
    ResetEvent(ov.hEvent);
    DWORD done = 0;
    if (!WriteFile(static_cast<HANDLE>(h_), data.data(), static_cast<DWORD>(data.size()), &done, &ov)) {
        if (GetLastError() != ERROR_IO_PENDING) throw TransportError(port_ + ": write failed: " + last_error());
        if (WaitForSingleObject(ov.hEvent, 2000) != WAIT_OBJECT_0) {
            CancelIo(static_cast<HANDLE>(h_));
            throw TransportError(port_ + ": write timed out");
        }
        if (!GetOverlappedResult(static_cast<HANDLE>(h_), &ov, &done, FALSE))
            throw TransportError(port_ + ": write failed: " + last_error());
    }
    if (done != data.size()) throw TransportError(port_ + ": short write");
}

Bytes SerialTransport::read(std::size_t n, double timeout) {
    if (!h_) throw TransportError(port_ + ": closed");
    Bytes out;
    out.reserve(n);
    auto end = std::chrono::steady_clock::now() + std::chrono::duration<double>(std::max(0.0, timeout));
    while (out.size() < n) {
        // bytes already queued
        DWORD errs = 0;
        COMSTAT st{};
        if (!ClearCommError(static_cast<HANDLE>(h_), &errs, &st))
            throw TransportError(port_ + ": read failed: " + last_error());
        DWORD want = static_cast<DWORD>(n - out.size());
        if (st.cbInQue == 0) {
            auto left = std::chrono::duration<double>(end - std::chrono::steady_clock::now()).count();
            if (left <= 0) break;
            // wait for the next byte: a 1-byte overlapped read bounded by the remaining time
            want = 1;
        } else {
            want = std::min<DWORD>(want, st.cbInQue);
        }
        std::uint8_t buf[4096];
        want = std::min<DWORD>(want, sizeof buf);
        OVERLAPPED ov{};
        ov.hEvent = static_cast<HANDLE>(ev_r_);
        ResetEvent(ov.hEvent);
        DWORD got = 0;
        if (!ReadFile(static_cast<HANDLE>(h_), buf, want, &got, &ov)) {
            if (GetLastError() != ERROR_IO_PENDING) throw TransportError(port_ + ": read failed: " + last_error());
            auto left = std::chrono::duration<double>(end - std::chrono::steady_clock::now()).count();
            DWORD ms = left > 0 ? static_cast<DWORD>(left * 1000.0) + 1 : 0;
            if (WaitForSingleObject(ov.hEvent, ms) != WAIT_OBJECT_0) {
                CancelIo(static_cast<HANDLE>(h_));
                GetOverlappedResult(static_cast<HANDLE>(h_), &ov, &got, TRUE);
                out.insert(out.end(), buf, buf + got);
                break;
            }
            if (!GetOverlappedResult(static_cast<HANDLE>(h_), &ov, &got, FALSE))
                throw TransportError(port_ + ": read failed: " + last_error());
        }
        out.insert(out.end(), buf, buf + got);
    }
    return out;
}

void SerialTransport::flush_input() {
    if (h_) PurgeComm(static_cast<HANDLE>(h_), PURGE_RXCLEAR | PURGE_RXABORT);
}

#else
// ================================================================= POSIX
namespace {
speed_t std_speed(long baud) {
    switch (baud) {
    case 9600: return B9600;
    case 19200: return B19200;
    case 38400: return B38400;
    case 57600: return B57600;
    case 115200: return B115200;
    case 230400: return B230400;
#ifdef B460800
    case 460800: return B460800;
#endif
#ifdef B921600
    case 921600: return B921600;
#endif
    default: return 0;
    }
}
}  // namespace

SerialTransport::SerialTransport(const std::string& port, double baud) : port_(port), baud_(baud) {
    fd_ = ::open(port.c_str(), O_RDWR | O_NOCTTY | O_NONBLOCK);
    if (fd_ < 0) throw TransportError(port + ": " + std::strerror(errno));
    termios tio{};
    if (tcgetattr(fd_, &tio) != 0) {
        std::string e = std::strerror(errno);
        close();
        throw TransportError(port + ": not a tty: " + e);
    }
    cfmakeraw(&tio);
    tio.c_cflag |= CLOCAL | CREAD;
    tio.c_cflag &= ~(CSTOPB | PARENB | CRTSCTS);
    tio.c_iflag &= ~(IXON | IXOFF | IXANY);
    tio.c_cc[VMIN] = 0;
    tio.c_cc[VTIME] = 0;
    speed_t sp = std_speed(static_cast<long>(baud));
    if (!sp) {
        close();
        throw TransportError(port + ": " + std::to_string(static_cast<long>(baud)) + " Bd is not a standard rate");
    }
    cfsetispeed(&tio, sp);
    cfsetospeed(&tio, sp);
    if (tcsetattr(fd_, TCSANOW, &tio) != 0) {
        std::string e = std::strerror(errno);
        close();
        throw TransportError(port + ": cannot configure: " + e);
    }
    tcflush(fd_, TCIOFLUSH);
}

SerialTransport::~SerialTransport() { close(); }

void SerialTransport::close() {
    if (fd_ >= 0) ::close(fd_);
    fd_ = -1;
}

void SerialTransport::write(const Bytes& data) {
    if (fd_ < 0) throw TransportError(port_ + ": closed");
    std::size_t off = 0;
    auto end = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    while (off < data.size()) {
        ssize_t k = ::write(fd_, data.data() + off, data.size() - off);
        if (k > 0) {
            off += static_cast<std::size_t>(k);
            continue;
        }
        if (k < 0 && errno != EAGAIN && errno != EINTR)
            throw TransportError(port_ + ": write failed: " + std::strerror(errno));
        if (std::chrono::steady_clock::now() > end) throw TransportError(port_ + ": write timed out");
        pollfd p{fd_, POLLOUT, 0};
        ::poll(&p, 1, 10);
    }
}

Bytes SerialTransport::read(std::size_t n, double timeout) {
    if (fd_ < 0) throw TransportError(port_ + ": closed");
    Bytes out;
    out.reserve(n);
    auto end = std::chrono::steady_clock::now() + std::chrono::duration<double>(std::max(0.0, timeout));
    while (out.size() < n) {
        std::uint8_t buf[4096];
        ssize_t k = ::read(fd_, buf, std::min(sizeof buf, n - out.size()));
        if (k > 0) {
            out.insert(out.end(), buf, buf + k);
            continue;
        }
        if (k < 0 && errno != EAGAIN && errno != EINTR)
            throw TransportError(port_ + ": read failed: " + std::strerror(errno));
        auto left = std::chrono::duration<double>(end - std::chrono::steady_clock::now()).count();
        if (left <= 0) break;
        pollfd p{fd_, POLLIN, 0};
        int ms = static_cast<int>(left * 1000.0) + 1;
        if (::poll(&p, 1, ms) < 0 && errno != EINTR)
            throw TransportError(port_ + ": poll failed: " + std::strerror(errno));
        if (p.revents & (POLLHUP | POLLERR)) {
            if (!(p.revents & POLLIN)) throw TransportError(port_ + ": device gone");
        }
    }
    return out;
}

void SerialTransport::flush_input() {
    if (fd_ >= 0) tcflush(fd_, TCIFLUSH);
}
#endif

}  // namespace afe

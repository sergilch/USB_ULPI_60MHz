// tcp.cpp - TcpTransport: raw byte stream over TCP (Winsock / BSD sockets)
#include "afe/transport.hpp"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
using sock_t = SOCKET;
static int last_sock_error() { return WSAGetLastError(); }
static void close_sock(sock_t s) { closesocket(s); }
#else
#include <cerrno>
#include <cstring>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
using sock_t = int;
static int last_sock_error() { return errno; }
static void close_sock(sock_t s) { ::close(s); }
#endif

#include <algorithm>
#include <chrono>

namespace afe {

namespace {
#ifdef _WIN32
struct WsaInit {
    WsaInit() { WSADATA d; WSAStartup(MAKEWORD(2, 2), &d); }
    ~WsaInit() { WSACleanup(); }
};
void wsa() { static WsaInit w; }
#else
void wsa() {}
#endif

bool wait_readable(sock_t s, int ms) {
#ifdef _WIN32
    WSAPOLLFD p{s, POLLRDNORM, 0};
    return WSAPoll(&p, 1, ms) > 0;
#else
    pollfd p{s, POLLIN, 0};
    return ::poll(&p, 1, ms) > 0;
#endif
}
}  // namespace

TcpTransport::TcpTransport(const std::string& host, int port, double baud)
    : name_("tcp:" + host + ":" + std::to_string(port)), baud_(baud) {
    wsa();
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* res = nullptr;
    if (getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &res) != 0 || !res)
        throw TransportError(name_ + ": cannot resolve " + host);
    sock_t s = static_cast<sock_t>(-1);
    for (addrinfo* a = res; a; a = a->ai_next) {
        s = ::socket(a->ai_family, a->ai_socktype, a->ai_protocol);
        if (s == static_cast<sock_t>(-1)) continue;
        if (::connect(s, a->ai_addr, static_cast<int>(a->ai_addrlen)) == 0) break;
        close_sock(s);
        s = static_cast<sock_t>(-1);
    }
    freeaddrinfo(res);
    if (s == static_cast<sock_t>(-1)) throw TransportError(name_ + ": connection refused");
    int one = 1;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&one), sizeof one);
    sock_ = static_cast<std::intptr_t>(s);
}

TcpTransport::~TcpTransport() { close(); }

void TcpTransport::close() {
    if (sock_ != -1) close_sock(static_cast<sock_t>(sock_));
    sock_ = -1;
}

void TcpTransport::write(const Bytes& data) {
    if (sock_ == -1) throw TransportError(name_ + ": closed");
    std::size_t off = 0;
    while (off < data.size()) {
        auto k = ::send(static_cast<sock_t>(sock_), reinterpret_cast<const char*>(data.data()) + off,
                        static_cast<int>(data.size() - off), 0);
        if (k <= 0) throw TransportError(name_ + ": send failed (" + std::to_string(last_sock_error()) + ")");
        off += static_cast<std::size_t>(k);
    }
}

Bytes TcpTransport::read(std::size_t n, double timeout) {
    if (sock_ == -1) throw TransportError(name_ + ": closed");
    Bytes out;
    auto end = std::chrono::steady_clock::now() + std::chrono::duration<double>(std::max(0.0, timeout));
    while (out.size() < n) {
        double left = std::chrono::duration<double>(end - std::chrono::steady_clock::now()).count();
        if (left <= 0) break;
        if (!wait_readable(static_cast<sock_t>(sock_), static_cast<int>(left * 1000.0) + 1)) continue;
        char buf[4096];
        auto k = ::recv(static_cast<sock_t>(sock_), buf, static_cast<int>(std::min(sizeof buf, n - out.size())), 0);
        if (k == 0) throw TransportError(name_ + ": connection closed");
        if (k < 0) throw TransportError(name_ + ": recv failed (" + std::to_string(last_sock_error()) + ")");
        out.insert(out.end(), buf, buf + k);
    }
    return out;
}

void TcpTransport::flush_input() {
    if (sock_ == -1) return;
    char buf[4096];
    while (wait_readable(static_cast<sock_t>(sock_), 0)) {
        auto k = ::recv(static_cast<sock_t>(sock_), buf, sizeof buf, 0);
        if (k <= 0) break;
    }
}

}  // namespace afe

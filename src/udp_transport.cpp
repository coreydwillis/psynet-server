#include "psynet/udp_transport.h"

#include <cstring>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace psynet {

namespace {

#ifdef _WIN32
struct WinsockInit {
    WinsockInit() {
        WSADATA wsa{};
        WSAStartup(MAKEWORD(2, 2), &wsa);
    }
    ~WinsockInit() { WSACleanup(); }
};
void ensure_winsock() {
    static WinsockInit init;
    (void)init;
}
#endif

} // namespace

UdpTransport::UdpTransport() {
#ifdef _WIN32
    ensure_winsock();
#endif
}

UdpTransport::~UdpTransport() {
    close();
}

bool UdpTransport::is_open() const {
    return sock_ >= 0;
}

bool UdpTransport::bind(std::uint16_t port) {
    close();

#ifdef _WIN32
    SOCKET s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) {
        return false;
    }
    u_long non_blocking = 1;
    if (::ioctlsocket(s, FIONBIO, &non_blocking) != 0) {
        ::closesocket(s);
        return false;
    }
    // Prevent Windows ICMP Port Unreachable errors from tripping WSAECONNRESET on recvfrom()
    constexpr DWORD kSioUdpConnReset = _WSAIOW(IOC_VENDOR, 12);
    BOOL conn_reset = FALSE;
    DWORD bytes_returned = 0;
    ::WSAIoctl(s, kSioUdpConnReset, &conn_reset, sizeof(conn_reset),
               nullptr, 0, &bytes_returned, nullptr, nullptr);
#else
    int s = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0) {
        return false;
    }
    int flags = ::fcntl(s, F_GETFL, 0);
    if (flags < 0 || ::fcntl(s, F_SETFL, flags | O_NONBLOCK) < 0) {
        ::close(s);
        return false;
    }
#endif

#ifdef _WIN32
    BOOL exclusive = TRUE;
    ::setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&exclusive), sizeof(exclusive));
#endif

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(port);

    if (::bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
#ifdef _WIN32
        ::closesocket(s);
#else
        ::close(s);
#endif
        return false;
    }

    sockaddr_in bound{};
#ifdef _WIN32
    int bound_len = sizeof(bound);
#else
    socklen_t bound_len = sizeof(bound);
#endif
    if (::getsockname(s, reinterpret_cast<sockaddr*>(&bound), &bound_len) == 0) {
        local_port_ = ntohs(bound.sin_port);
    } else {
        local_port_ = port;
    }

    sock_ = static_cast<std::intptr_t>(s);
    return true;
}

void UdpTransport::close() {
    if (!is_open()) {
        return;
    }
#ifdef _WIN32
    ::closesocket(static_cast<SOCKET>(sock_));
#else
    ::close(static_cast<int>(sock_));
#endif
    sock_ = -1;
    local_port_ = 0;
}

bool UdpTransport::send_to(const Endpoint& to, const std::vector<std::uint8_t>& data) {
    if (!is_open() || data.empty()) {
        return false;
    }

    sockaddr_in dest{};
    dest.sin_family = AF_INET;
    dest.sin_port = htons(to.port);
    if (::inet_pton(AF_INET, to.ip.c_str(), &dest.sin_addr) != 1) {
        return false;
    }

#ifdef _WIN32
    int sent = ::sendto(static_cast<SOCKET>(sock_),
                        reinterpret_cast<const char*>(data.data()),
                        static_cast<int>(data.size()),
                        0,
                        reinterpret_cast<const sockaddr*>(&dest),
                        sizeof(dest));
    return sent == static_cast<int>(data.size());
#else
    ssize_t sent = ::sendto(static_cast<int>(sock_),
                            data.data(),
                            data.size(),
                            0,
                            reinterpret_cast<const sockaddr*>(&dest),
                            sizeof(dest));
    return sent == static_cast<ssize_t>(data.size());
#endif
}

bool UdpTransport::poll_receive(ReceivedDatagram& out) {
    if (!is_open()) {
        return false;
    }

    // Kept between calls. Clearing 64 KB for every datagram is most of the work of a small one.
    thread_local std::vector<std::uint8_t> buf(65535);
    for (int attempts = 0; attempts < 8; ++attempts) {
        sockaddr_in src{};
#ifdef _WIN32
        int src_len = sizeof(src);
        int n = ::recvfrom(static_cast<SOCKET>(sock_),
                           reinterpret_cast<char*>(buf.data()),
                           static_cast<int>(buf.size()),
                           0,
                           reinterpret_cast<sockaddr*>(&src),
                           &src_len);
        if (n <= 0) {
            if (n < 0 && ::WSAGetLastError() == WSAEMSGSIZE) {
                continue;
            }
            return false;
        }
#else
        socklen_t src_len = sizeof(src);
        ssize_t n = ::recvfrom(static_cast<int>(sock_),
                               buf.data(),
                               buf.size(),
                               0,
                               reinterpret_cast<sockaddr*>(&src),
                               &src_len);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) {
                continue;
            }
            return false;
        }
#endif

        char ip_str[INET_ADDRSTRLEN] = {};
        ::inet_ntop(AF_INET, &src.sin_addr, ip_str, sizeof(ip_str));
        out.from.ip = ip_str;
        out.from.port = ntohs(src.sin_port);
        out.payload.assign(buf.begin(), buf.begin() + n);
        return true;
    }
    return false;
}

std::string UdpTransport::resolve_ipv4(const std::string& host_or_ip) {
    if (host_or_ip.empty()) {
        return {};
    }
#ifdef _WIN32
    ensure_winsock();
#endif
    in_addr direct{};
    if (::inet_pton(AF_INET, host_or_ip.c_str(), &direct) == 1) {
        char ip_str[INET_ADDRSTRLEN] = {};
        if (::inet_ntop(AF_INET, &direct, ip_str, sizeof(ip_str))) {
            return std::string(ip_str);
        }
        return host_or_ip;
    }

    // Reject bare numeric strings (such as a port number accidentally entered as a host)
    // because POSIX getaddrinfo interprets integer strings as 32-bit IPv4 addresses (e.g. "27779" -> 0.0.108.131).
    bool all_digits = true;
    for (unsigned char ch : host_or_ip) {
        if (ch < '0' || ch > '9') {
            all_digits = false;
            break;
        }
    }
    if (all_digits) {
        return {};
    }

    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    addrinfo* res = nullptr;
    if (::getaddrinfo(host_or_ip.c_str(), nullptr, &hints, &res) != 0 || !res) {
        return {};
    }
    std::string resolved;
    for (addrinfo* p = res; p != nullptr; p = p->ai_next) {
        if (p->ai_family == AF_INET && p->ai_addr) {
            const auto* sin = reinterpret_cast<const sockaddr_in*>(p->ai_addr);
            char ip_str[INET_ADDRSTRLEN] = {};
            if (::inet_ntop(AF_INET, &sin->sin_addr, ip_str, sizeof(ip_str))) {
                resolved = ip_str;
                break;
            }
        }
    }
    ::freeaddrinfo(res);
    return resolved;
}

} // namespace psynet

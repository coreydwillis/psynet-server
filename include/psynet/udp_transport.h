#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace psynet {

struct Endpoint {
    std::string ip;
    std::uint16_t port = 0;

    bool operator==(const Endpoint& other) const {
        return ip == other.ip && port == other.port;
    }
};

struct ReceivedDatagram {
    Endpoint from;
    std::vector<std::uint8_t> payload;
};

// Zero-dependency cross-platform non-blocking IPv4 UDP transport (POSIX + Winsock2)
class UdpTransport {
public:
    UdpTransport();
    ~UdpTransport();

    UdpTransport(const UdpTransport&) = delete;
    UdpTransport& operator=(const UdpTransport&) = delete;

    // Bind to port (pass 0 for OS-assigned ephemeral port)
    bool bind(std::uint16_t port);
    void close();

    bool is_open() const;
    std::uint16_t local_port() const { return local_port_; }

    bool send_to(const Endpoint& to, const std::vector<std::uint8_t>& data);
    bool poll_receive(ReceivedDatagram& out);
    // Waits up to timeout_ms for a datagram to become readable (returns true if readable).
    bool wait_readable(int timeout_ms);

    // Resolves an IPv4 address or DNS hostname to a canonical dotted-quad IPv4 string (empty on failure).
    static std::string resolve_ipv4(const std::string& host_or_ip);
    // Parses and canonicalizes a literal IPv4 address without DNS lookup (empty on failure).
    static std::string canonicalize_ipv4(const std::string& ip);

private:
    std::intptr_t sock_ = -1;
    std::uint16_t local_port_ = 0;
    std::vector<std::uint8_t> recv_buf_;
};

} // namespace psynet

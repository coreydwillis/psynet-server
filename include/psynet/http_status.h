#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace psynet {

// Lightweight, single-threaded, non-blocking HTTP/1.1 server for /status, /metrics, and /healthz.
// Binds to 127.0.0.1 by default and enforces strict request size, concurrency, and timeout caps.
class HttpStatusServer {
public:
    using SnapshotFn = std::function<std::string()>;

    HttpStatusServer() = default;
    ~HttpStatusServer() { stop(); }

    HttpStatusServer(const HttpStatusServer&) = delete;
    HttpStatusServer& operator=(const HttpStatusServer&) = delete;

    bool start(const std::string& bind_ipv4, std::uint16_t port,
               SnapshotFn status_json_fn, SnapshotFn metrics_fn);
    void stop();

    bool is_running() const { return listen_fd_ != kInvalidSocket; }
    std::uint16_t local_port() const { return local_port_; }
    const std::string& bind_address() const { return bind_address_; }

    // Accepts pending connections and progresses non-blocking reads/writes.
    // Returns true if any client activity occurred.
    bool poll_once();

private:
    static constexpr std::intptr_t kInvalidSocket = -1;
    static constexpr std::size_t kMaxClients = 16;
    static constexpr std::size_t kMaxRequestBytes = 2048;

    struct Client {
        std::intptr_t fd = kInvalidSocket;
        std::string req;
        std::string resp;
        std::size_t resp_offset = 0;
        std::chrono::steady_clock::time_point accepted_at{};
    };

    std::string build_response(const std::string& request) const;
    static void close_socket(std::intptr_t fd);

    std::intptr_t listen_fd_ = kInvalidSocket;
    std::uint16_t local_port_ = 0;
    std::string bind_address_;
    SnapshotFn status_json_fn_;
    SnapshotFn metrics_fn_;
    std::vector<Client> clients_;
};

} // namespace psynet

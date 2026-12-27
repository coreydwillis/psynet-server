#include "psynet/http_status.h"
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
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace psynet {

namespace {

#ifdef _WIN32
void ensure_winsock_http() {
    static bool initialized = false;
    if (!initialized) {
        WSADATA wsa{};
        if (::WSAStartup(MAKEWORD(2, 2), &wsa) == 0) {
            initialized = true;
        }
    }
}

bool set_nonblocking(std::intptr_t fd) {
    u_long mode = 1;
    return ::ioctlsocket(static_cast<SOCKET>(fd), FIONBIO, &mode) == 0;
}

bool is_would_block() {
    const int err = ::WSAGetLastError();
    return err == WSAEWOULDBLOCK;
}
#else
bool set_nonblocking(std::intptr_t fd) {
    const int flags = ::fcntl(static_cast<int>(fd), F_GETFL, 0);
    return flags >= 0 && ::fcntl(static_cast<int>(fd), F_SETFL, flags | O_NONBLOCK) == 0;
}

bool is_would_block() {
    return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
}
#endif

std::string make_http_response(const char* status_line, const char* content_type,
                               const std::string& body, bool head_only,
                               const char* extra_headers = "") {
    std::string resp;
    resp.reserve(256 + (head_only ? 0 : body.size()));
    resp += "HTTP/1.1 ";
    resp += status_line;
    resp += "\r\nContent-Type: ";
    resp += content_type;
    resp += "\r\nContent-Length: ";
    resp += std::to_string(body.size());
    resp += "\r\nCache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\nConnection: close\r\n";
    if (extra_headers && *extra_headers) {
        resp += extra_headers;
    }
    resp += "\r\n";
    if (!head_only) {
        resp += body;
    }
    return resp;
}

} // namespace

void HttpStatusServer::close_socket(std::intptr_t fd) {
    if (fd == kInvalidSocket) return;
#ifdef _WIN32
    ::closesocket(static_cast<SOCKET>(fd));
#else
    ::close(static_cast<int>(fd));
#endif
}

bool HttpStatusServer::start(const std::string& bind_ipv4, std::uint16_t port,
                             SnapshotFn status_json_fn, SnapshotFn metrics_fn) {
    stop();
    const std::string canonical = UdpTransport::canonicalize_ipv4(bind_ipv4);
    if (canonical.empty()) {
        return false;
    }
#ifdef _WIN32
    ensure_winsock_http();
    SOCKET s = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) return false;
    const std::intptr_t fd = static_cast<std::intptr_t>(s);
    BOOL exclusive = TRUE;
    ::setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&exclusive), sizeof(exclusive));
#else
    const int s = ::socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return false;
    const std::intptr_t fd = static_cast<std::intptr_t>(s);
    int reuse = 1;
    ::setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
#endif

    if (!set_nonblocking(fd)) {
        close_socket(fd);
        return false;
    }

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (::inet_pton(AF_INET, canonical.c_str(), &addr.sin_addr) != 1) {
        close_socket(fd);
        return false;
    }

    if (::bind(
#ifdef _WIN32
            static_cast<SOCKET>(fd),
#else
            static_cast<int>(fd),
#endif
            reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0) {
        close_socket(fd);
        return false;
    }

    if (::listen(
#ifdef _WIN32
            static_cast<SOCKET>(fd),
#else
            static_cast<int>(fd),
#endif
            16) != 0) {
        close_socket(fd);
        return false;
    }

    sockaddr_in bound{};
#ifdef _WIN32
    int bound_len = sizeof(bound);
    if (::getsockname(static_cast<SOCKET>(fd), reinterpret_cast<sockaddr*>(&bound), &bound_len) != 0) {
        close_socket(fd);
        return false;
    }
#else
    socklen_t bound_len = sizeof(bound);
    if (::getsockname(static_cast<int>(fd), reinterpret_cast<sockaddr*>(&bound), &bound_len) != 0) {
        close_socket(fd);
        return false;
    }
#endif

    listen_fd_ = fd;
    local_port_ = ntohs(bound.sin_port);
    bind_address_ = canonical;
    status_json_fn_ = std::move(status_json_fn);
    metrics_fn_ = std::move(metrics_fn);
    return true;
}

void HttpStatusServer::stop() {
    for (auto& c : clients_) {
        close_socket(c.fd);
    }
    clients_.clear();
    close_socket(listen_fd_);
    listen_fd_ = kInvalidSocket;
    local_port_ = 0;
    bind_address_.clear();
}

std::string HttpStatusServer::build_response(const std::string& request) const {
    const std::size_t line_end = request.find('\n');
    std::string line = (line_end == std::string::npos) ? request : request.substr(0, line_end);
    if (!line.empty() && line.back() == '\r') line.pop_back();

    const std::size_t sp1 = line.find(' ');
    if (sp1 == std::string::npos) {
        return make_http_response("400 Bad Request", "text/plain; charset=utf-8", "bad request\n", false);
    }
    const std::size_t sp2 = line.find(' ', sp1 + 1);
    if (sp2 == std::string::npos) {
        return make_http_response("400 Bad Request", "text/plain; charset=utf-8", "bad request\n", false);
    }

    const std::string method = line.substr(0, sp1);
    std::string target = line.substr(sp1 + 1, sp2 - sp1 - 1);
    if (const std::size_t q = target.find('?'); q != std::string::npos) {
        target.resize(q);
    }

    if (method != "GET" && method != "HEAD") {
        return make_http_response("405 Method Not Allowed", "text/plain; charset=utf-8",
                                  "method not allowed\n", false, "Allow: GET, HEAD\r\n");
    }
    const bool head_only = (method == "HEAD");

    if (target == "/" || target == "/status" || target == "/status.json") {
        const std::string body = status_json_fn_ ? status_json_fn_() : "{}";
        return make_http_response("200 OK", "application/json; charset=utf-8", body, head_only);
    }
    if (target == "/metrics") {
        const std::string body = metrics_fn_ ? metrics_fn_() : "";
        return make_http_response("200 OK", "text/plain; version=0.0.4; charset=utf-8", body, head_only);
    }
    if (target == "/healthz") {
        return make_http_response("200 OK", "text/plain; charset=utf-8", "ok\n", head_only);
    }
    return make_http_response("404 Not Found", "text/plain; charset=utf-8", "not found\n", head_only);
}

bool HttpStatusServer::poll_once() {
    if (!is_running()) return false;

    bool active = false;
    const auto now = std::chrono::steady_clock::now();

    // Accept up to 8 pending connections per tick.
    for (int i = 0; i < 8; ++i) {
        sockaddr_in peer{};
#ifdef _WIN32
        int peer_len = sizeof(peer);
        SOCKET c = ::accept(static_cast<SOCKET>(listen_fd_), reinterpret_cast<sockaddr*>(&peer), &peer_len);
        if (c == INVALID_SOCKET) break;
        const std::intptr_t cfd = static_cast<std::intptr_t>(c);
#else
        socklen_t peer_len = sizeof(peer);
        const int c = ::accept(static_cast<int>(listen_fd_), reinterpret_cast<sockaddr*>(&peer), &peer_len);
        if (c < 0) break;
        const std::intptr_t cfd = static_cast<std::intptr_t>(c);
#ifdef SO_NOSIGPIPE
        int nosig = 1;
        ::setsockopt(c, SOL_SOCKET, SO_NOSIGPIPE, &nosig, sizeof(nosig));
#endif
#endif
        if (clients_.size() >= kMaxClients || !set_nonblocking(cfd)) {
            close_socket(cfd);
            continue;
        }
        clients_.push_back(Client{cfd, {}, {}, 0, now});
        active = true;
    }

    for (auto it = clients_.begin(); it != clients_.end();) {
        bool close_now = false;
        if (now - it->accepted_at > std::chrono::seconds(2)) {
            close_now = true;
        } else if (it->resp.empty()) {
            char buf[1024];
#ifdef _WIN32
            const int n = ::recv(static_cast<SOCKET>(it->fd), buf, sizeof(buf), 0);
#else
            const ssize_t n = ::recv(static_cast<int>(it->fd), buf, sizeof(buf), 0);
#endif
            if (n > 0) {
                active = true;
                it->req.append(buf, static_cast<std::size_t>(n));
                if (it->req.size() > kMaxRequestBytes) {
                    it->resp = make_http_response("413 Payload Too Large", "text/plain; charset=utf-8",
                                                  "request too large\n", false);
                } else if (it->req.find("\r\n\r\n") != std::string::npos ||
                           it->req.find("\n\n") != std::string::npos) {
                    it->resp = build_response(it->req);
                }
            } else if (n == 0) {
                close_now = true;
            } else if (!is_would_block()) {
                close_now = true;
            }
        }

        if (!close_now && !it->resp.empty()) {
            const std::size_t remaining = it->resp.size() - it->resp_offset;
#ifdef _WIN32
            const int sent = ::send(static_cast<SOCKET>(it->fd),
                                    it->resp.data() + it->resp_offset,
                                    static_cast<int>(remaining), 0);
#elif defined(MSG_NOSIGNAL)
            const ssize_t sent = ::send(static_cast<int>(it->fd),
                                        it->resp.data() + it->resp_offset,
                                        remaining, MSG_NOSIGNAL);
#else
            const ssize_t sent = ::send(static_cast<int>(it->fd),
                                        it->resp.data() + it->resp_offset,
                                        remaining, 0);
#endif
            if (sent > 0) {
                active = true;
                it->resp_offset += static_cast<std::size_t>(sent);
                if (it->resp_offset >= it->resp.size()) {
                    close_now = true;
                }
            } else if (sent == 0 || !is_would_block()) {
                close_now = true;
            }
        }

        if (close_now) {
            close_socket(it->fd);
            it = clients_.erase(it);
        } else {
            ++it;
        }
    }

    return active;
}

} // namespace psynet

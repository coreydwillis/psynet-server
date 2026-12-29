#include "psynet/http_status.h"
#include "psynet/relay_server.h"

#include <atomic>
#include <charconv>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <exception>
#include <iostream>
#include <memory>
#include <random>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>

namespace {

std::atomic<bool> g_keep_running{true};

void handle_signal(int) {
    g_keep_running.store(false);
}

std::string trim_str(const std::string& s) {
    const auto a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return {};
    const auto b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

// Reads PSYNET_<name>. An empty value counts as unset.
const char* setting(const std::string& name) {
    const char* value = std::getenv(("PSYNET_" + name).c_str());
    return value && *value ? value : nullptr;
}

template <typename T>
bool parse_uint_range(std::string_view input, T min_val, T max_val, T& out) {
    std::uint64_t parsed = 0;
    const auto res = std::from_chars(input.data(), input.data() + input.size(), parsed);
    if (res.ec != std::errc{} || res.ptr != input.data() + input.size()) return false;
    if (parsed < static_cast<std::uint64_t>(min_val) || parsed > static_cast<std::uint64_t>(max_val)) return false;
    out = static_cast<T>(parsed);
    return true;
}

bool parse_bool_flag(std::string_view input, bool& out) {
    if (input == "1" || input == "true" || input == "yes") {
        out = true;
        return true;
    }
    if (input == "0" || input == "false" || input == "no") {
        out = false;
        return true;
    }
    return false;
}

} // namespace

int main(int argc, char** argv) {
    std::uint16_t port = psynet::RelayServer::kDefaultPort;
    std::string blocklist_path;
    bool private_only = false;
    std::string banlist_path;
    std::string closed_rooms_path;
    std::string server_name;
    std::string motd;
    std::string games;
    std::string keys;
    std::string official_only;
    std::string status_json_path;
    std::string config_path;
    bool run_health_check = false;
    std::string health_check_target;
    std::uint16_t http_port = 0;
    std::string http_bind = "127.0.0.1";
    std::size_t max_rooms = psynet::RelayServer::kMaxRooms;
    std::size_t relay_room_kbps = 0;
    std::size_t relay_rate_limit = 0;

    // Precedence: --config defaults < environment variables < CLI flags
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--config" || arg == "-c") {
            if (i + 1 >= argc) {
                std::cerr << "[psynet] Missing value for " << arg << "\n";
                return 1;
            }
            config_path = argv[++i];
        }
    }
    std::unordered_map<std::string, std::string> game_names;
    std::unordered_map<std::string, std::string> game_motds;
    if (!config_path.empty()) {
        std::ifstream cfg(config_path);
        if (!cfg.is_open()) {
            std::cerr << "[psynet] Failed to open config file: " << config_path << "\n";
            return 1;
        }
        std::string line;
        std::size_t lines_read = 0;
        while (lines_read < 1024 && std::getline(cfg, line)) {
            ++lines_read;
            if (line.size() > 512) continue;
            line = trim_str(line);
            if (line.empty() || line[0] == '#' || line[0] == ';' || line[0] == '[') continue;
            const auto eq = line.find('=');
            if (eq == std::string::npos) continue;
            const std::string k = trim_str(line.substr(0, eq));
            const std::string v = trim_str(line.substr(eq + 1));
            if (k == "port") {
                if (!parse_uint_range<std::uint16_t>(v, 1, 65535, port)) {
                    std::cerr << "[psynet] Invalid port in config: '" << v << "' (expected 1..65535)\n";
                    return 1;
                }
            } else if (k == "name" || k == "server_name") {
                server_name = v;
            } else if (k == "games") {
                games = v;
            } else if (k == "keys") {
                keys = v;
            } else if (k == "official_only") {
                official_only = v;
            } else if (k == "motd") {
                motd = v;
            } else if (k == "status_json") {
                status_json_path = v;
            } else if (k == "blocklist") {
                blocklist_path = v;
            } else if (k == "banlist") {
                banlist_path = v;
            } else if (k == "closed_rooms") {
                closed_rooms_path = v;
            } else if (k == "max_rooms") {
                if (!parse_uint_range<std::size_t>(v, 1, 1024, max_rooms)) {
                    std::cerr << "[psynet] Invalid max_rooms in config: '" << v << "' (expected 1..1024)\n";
                    return 1;
                }
            } else if (k == "private_only") {
                if (!parse_bool_flag(v, private_only)) {
                    std::cerr << "[psynet] Invalid private_only in config: '" << v << "' (expected 0 or 1)\n";
                    return 1;
                }
            } else if (k == "relay_room_kbps") {
                if (!parse_uint_range<std::size_t>(v, 4, 1048576, relay_room_kbps)) {
                    std::cerr << "[psynet] Invalid relay_room_kbps in config: '" << v << "' (expected 4..1048576)\n";
                    return 1;
                }
            } else if (k == "relay_rate_limit") {
                if (!parse_uint_range<std::size_t>(v, 1, 100000, relay_rate_limit)) {
                    std::cerr << "[psynet] Invalid relay_rate_limit in config: '" << v << "' (expected 1..100000)\n";
                    return 1;
                }
            } else if (k == "http_port") {
                if (!parse_uint_range<std::uint16_t>(v, 0, 65535, http_port)) {
                    std::cerr << "[psynet] Invalid http_port in config: '" << v << "' (expected 0..65535)\n";
                    return 1;
                }
            } else if (k == "http_bind") {
                http_bind = v;
            } else if (k.rfind("name_", 0) == 0 && k.size() > 5) {
                game_names[k.substr(5)] = v;
            } else if (k.rfind("motd_", 0) == 0 && k.size() > 5) {
                game_motds[k.substr(5)] = v;
            }
        }
    }

    // Optional environment overrides (ideal for Docker / systemd / Fly.io)
    if (const char* v = setting("PORT")) {
        if (!parse_uint_range<std::uint16_t>(v, 1, 65535, port)) {
            std::cerr << "[psynet] Invalid PSYNET_PORT: '" << v << "' (expected 1..65535)\n";
            return 1;
        }
    }
    if (const char* v = setting("HTTP_PORT")) {
        if (!parse_uint_range<std::uint16_t>(v, 0, 65535, http_port)) {
            std::cerr << "[psynet] Invalid PSYNET_HTTP_PORT: '" << v << "' (expected 0..65535)\n";
            return 1;
        }
    }
    if (const char* v = setting("HTTP_BIND")) http_bind = v;
    if (const char* v = setting("PRIVATE_ONLY")) {
        if (!parse_bool_flag(v, private_only)) {
            std::cerr << "[psynet] Invalid PSYNET_PRIVATE_ONLY: '" << v << "' (expected 0 or 1)\n";
            return 1;
        }
    }
    if (const char* v = setting("NAME")) server_name = v;
    if (const char* v = setting("GAMES")) games = v;
    if (const char* v = setting("KEYS")) keys = v;
    if (const char* v = setting("OFFICIAL_ONLY")) official_only = v;
    if (const char* v = setting("MOTD")) motd = v;
    if (const char* v = setting("STATUS_JSON")) status_json_path = v;
    if (const char* v = setting("BLOCKLIST")) blocklist_path = v;
    if (const char* v = setting("BANLIST")) banlist_path = v;
    if (const char* v = setting("CLOSED_ROOMS")) closed_rooms_path = v;
    if (const char* v = setting("RELAY_ROOM_KBPS")) {
        if (!parse_uint_range<std::size_t>(v, 4, 1048576, relay_room_kbps)) {
            std::cerr << "[psynet] Invalid PSYNET_RELAY_ROOM_KBPS: '" << v << "' (expected 4..1048576)\n";
            return 1;
        }
    }
    if (const char* v = setting("RELAY_RATE_LIMIT")) {
        if (!parse_uint_range<std::size_t>(v, 1, 100000, relay_rate_limit)) {
            std::cerr << "[psynet] Invalid PSYNET_RELAY_RATE_LIMIT: '" << v << "' (expected 1..100000)\n";
            return 1;
        }
    }
    std::size_t relay_total_kbps = 0;
    if (const char* v = setting("RELAY_TOTAL_KBPS")) {
        if (!parse_uint_range<std::size_t>(v, 4, 16777216, relay_total_kbps)) {
            std::cerr << "[psynet] Invalid PSYNET_RELAY_TOTAL_KBPS: '" << v << "' (expected 4..16777216)\n";
            return 1;
        }
    }
    if (const char* v = setting("MAX_ROOMS")) {
        if (!parse_uint_range<std::size_t>(v, 1, 1024, max_rooms)) {
            std::cerr << "[psynet] Invalid PSYNET_MAX_ROOMS: '" << v << "' (expected 1..1024)\n";
            return 1;
        }
    }

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        auto need_value = [&]() -> const char* {
            if (i + 1 >= argc) {
                std::cerr << "[psynet] Missing value for " << arg << "\n";
                return nullptr;
            }
            return argv[++i];
        };
        if (arg == "--config" || arg == "-c") {
            ++i; // Already loaded above
        } else if (arg == "--port" || arg == "-p") {
            const char* v = need_value();
            if (!v || !parse_uint_range<std::uint16_t>(v, 1, 65535, port)) {
                if (v) std::cerr << "[psynet] Invalid --port: '" << v << "' (expected 1..65535)\n";
                return 1;
            }
        } else if (arg == "--name" || arg == "-n") {
            const char* v = need_value();
            if (!v) return 1;
            server_name = v;
        } else if (arg == "--games" || arg == "-g") {
            const char* v = need_value();
            if (!v) return 1;
            games = v;
        } else if (arg == "--keys") {
            const char* v = need_value();
            if (!v) return 1;
            keys = v;
        } else if (arg == "--official-only") {
            const char* v = need_value();
            if (!v) return 1;
            official_only = v;
        } else if (arg == "--motd") {
            const char* v = need_value();
            if (!v) return 1;
            motd = v;
        } else if (arg == "--status-json") {
            const char* v = need_value();
            if (!v) return 1;
            status_json_path = v;
        } else if (arg == "--max-rooms") {
            const char* v = need_value();
            if (!v || !parse_uint_range<std::size_t>(v, 1, 1024, max_rooms)) {
                if (v) std::cerr << "[psynet] Invalid --max-rooms: '" << v << "' (expected 1..1024)\n";
                return 1;
            }
        } else if (arg == "--relay-room-kbps") {
            const char* v = need_value();
            if (!v || !parse_uint_range<std::size_t>(v, 4, 1048576, relay_room_kbps)) {
                if (v) std::cerr << "[psynet] Invalid --relay-room-kbps: '" << v << "' (expected 4..1048576)\n";
                return 1;
            }
        } else if (arg == "--relay-rate-limit") {
            const char* v = need_value();
            if (!v || !parse_uint_range<std::size_t>(v, 1, 100000, relay_rate_limit)) {
                if (v) std::cerr << "[psynet] Invalid --relay-rate-limit: '" << v << "' (expected 1..100000)\n";
                return 1;
            }
        } else if (arg == "--private-only") {
            private_only = true;
        } else if (arg == "--blocklist" || arg == "-b") {
            const char* v = need_value();
            if (!v) return 1;
            blocklist_path = v;
        } else if (arg == "--banlist") {
            const char* v = need_value();
            if (!v) return 1;
            banlist_path = v;
        } else if (arg == "--closed-rooms") {
            const char* v = need_value();
            if (!v) return 1;
            closed_rooms_path = v;
        } else if (arg == "--http-port") {
            const char* v = need_value();
            if (!v || !parse_uint_range<std::uint16_t>(v, 0, 65535, http_port)) {
                if (v) std::cerr << "[psynet] Invalid --http-port: '" << v << "' (expected 0..65535)\n";
                return 1;
            }
        } else if (arg == "--http-bind") {
            const char* v = need_value();
            if (!v) return 1;
            http_bind = v;
        } else if (arg == "--health-check") {
            run_health_check = true;
            if (i + 1 < argc && argv[i + 1][0] != '\0' && argv[i + 1][0] != '-') {
                health_check_target = argv[++i];
            }
        } else if (arg == "--help" || arg == "-h") {
            std::cout << "psynet_server - UDP room directory and relay for one or more games\n"
                      << "Usage: psynet_server [port] [--port 27779] [--name \"My Server\"]\n"
                      << "                     [--games \"psychonauts, dcote:32\"] (default: psychonauts)\n"
                      << "                     [--official-only psychonauts] [--keys \"mygame:1:<public key>\"]\n"
                      << "                     [--motd \"Welcome!\"] [--status-json /tmp/psynet-status.json]\n"
                      << "                     [--http-port 9100] [--http-bind 127.0.0.1]\n"
                      << "                     [--max-rooms 256] [--relay-room-kbps 2048]\n"
                      << "                     [--relay-rate-limit 400] [--private-only]\n"
                      << "                     [--blocklist /path/wordlist.txt]\n"
                      << "                     [--banlist /path/banned-ips.txt]\n"
                      << "                     [--closed-rooms /path/closed-rooms.txt]\n"
                      << "                     [--config /etc/psynet.ini]\n"
                      << "                     [--health-check 127.0.0.1:27779]\n";
            return 0;
        } else if (!arg.empty() && arg[0] >= '0' && arg[0] <= '9') {
            if (!parse_uint_range<std::uint16_t>(arg, 1, 65535, port)) {
                std::cerr << "[psynet] Invalid port argument: '" << arg << "' (expected 1..65535)\n";
                return 1;
            }
        } else {
            std::cerr << "[psynet] Unknown argument: '" << arg << "' (use --help)\n";
            return 1;
        }
    }

    if (run_health_check) {
        if (health_check_target.empty()) {
            health_check_target = "127.0.0.1:" + std::to_string(port);
        }
        std::string host = health_check_target;
        std::uint16_t hc_port = port;
        const auto colon = host.rfind(':');
        if (colon != std::string::npos) {
            const std::string port_str = host.substr(colon + 1);
            if (!parse_uint_range<std::uint16_t>(port_str, 1, 65535, hc_port)) {
                std::cerr << "[psynet] Health check failed: invalid port '" << port_str << "'\n";
                return 1;
            }
            host = host.substr(0, colon);
        }
        const std::string ip = psynet::UdpTransport::resolve_ipv4(host);
        if (ip.empty()) {
            std::cerr << "[psynet] Health check failed: could not resolve '" << host << "'\n";
            return 1;
        }
        psynet::UdpTransport probe;
        if (!probe.bind(0)) {
            std::cerr << "[psynet] Health check failed: could not open UDP socket\n";
            return 1;
        }
        const psynet::Endpoint target{ip, hc_port};
        const std::string req = "PSYRELAY1|STATS";
        const std::vector<std::uint8_t> req_bytes(req.begin(), req.end());
        psynet::ReceivedDatagram d{};
        for (int retry = 0; retry < 3; ++retry) {
            probe.send_to(target, req_bytes);
            for (int attempt = 0; attempt < 5; ++attempt) {
                if (!probe.wait_readable(100)) continue;
                while (probe.poll_receive(d)) {
                    if (!(d.from == target)) continue;
                    const std::string reply(reinterpret_cast<const char*>(d.payload.data()), d.payload.size());
                    if (reply.rfind("PSYRELAY1|STATS|", 0) == 0) {
                        std::cout << reply << "\n";
                        return 0;
                    }
                }
            }
        }
        std::cerr << "[psynet] Health check failed: no response from " << ip << ":" << hc_port << "\n";
        return 1;
    }

    std::signal(SIGINT, handle_signal);
    std::signal(SIGTERM, handle_signal);
#ifdef SIGPIPE
    std::signal(SIGPIPE, SIG_IGN);
#endif

    std::unique_ptr<psynet::RelayServer> server_ptr;
    try {
        server_ptr = std::make_unique<psynet::RelayServer>();
    } catch (const std::exception& error) {
        std::cerr << "[psynet] The system has no source of randomness: " << error.what() << "\n";
        return 1;
    }
    psynet::RelayServer& server = *server_ptr;
    server.set_max_rooms(max_rooms);
    if (relay_room_kbps) server.set_relay_room_bytes_per_sec(relay_room_kbps * 1024);
    if (relay_total_kbps) server.set_relay_total_bytes_per_sec(relay_total_kbps * 1024);
    if (relay_rate_limit) server.set_relay_rate_limit(relay_rate_limit);
    std::string games_error;
    if (!games.empty() && !server.set_games(games, games_error)) {
        std::cerr << "[psynet] Invalid games setting: " << games_error << "\n";
        return 1;
    }
    if (!server.set_keys(keys, games_error)) {
        std::cerr << "[psynet] Invalid keys setting: " << games_error << "\n";
        return 1;
    }
    if (!server.set_official_only(official_only, games_error)) {
        std::cerr << "[psynet] Invalid official-only setting: " << games_error << "\n";
        return 1;
    }
    server.set_private_only(private_only);
    if (!server_name.empty()) {
        server.set_server_label(server_name);
    }
    if (!motd.empty()) {
        server.set_motd(motd);
    }
    for (const auto& rule : server.games()) {
        if (const auto it = game_names.find(rule.id); it != game_names.end() && !it->second.empty()) {
            server.set_game_label(rule.id, it->second);
        }
        if (const auto it = game_motds.find(rule.id); it != game_motds.end() && !it->second.empty()) {
            server.set_game_motd(rule.id, it->second);
        }
        if (const char* v = setting(("NAME_" + rule.id).c_str()); v && *v) {
            server.set_game_label(rule.id, v);
        }
        if (const char* v = setting(("MOTD_" + rule.id).c_str()); v && *v) {
            server.set_game_motd(rule.id, v);
        }
    }
    if (!blocklist_path.empty()) {
        if (server.load_blocklist_file(blocklist_path)) {
            std::cout << "[psynet] Loaded " << server.blocklist_size()
                      << " external word-filter entries from " << blocklist_path << "\n";
        } else {
            std::cout << "[psynet] Watching word blocklist path " << blocklist_path
                      << " (file not present yet; will hot-reload when created)\n";
        }
    }
    if (!banlist_path.empty()) {
        if (server.load_ip_banlist_file(banlist_path)) {
            std::cout << "[psynet] Loaded " << server.banned_ip_count()
                      << " IP banlist entries from " << banlist_path << "\n";
            if (server.skipped_ban_count()) {
                std::cout << "[psynet] Skipped " << server.skipped_ban_count()
                          << " ban lines. They aren't an IPv4 address or range, or the list is full\n";
            }
        } else {
            std::cout << "[psynet] Watching IP banlist path " << banlist_path
                      << " (file missing or not readable yet; will hot-reload when it is)\n";
        }
    }
    if (closed_rooms_path.empty() && !banlist_path.empty()) {
        const auto parent = std::filesystem::path(banlist_path).parent_path();
        closed_rooms_path = (parent.empty() ? std::filesystem::path("closed-rooms.txt") : parent / "closed-rooms.txt").string();
    }
    if (!closed_rooms_path.empty()) {
        if (server.load_closed_rooms_file(closed_rooms_path)) {
            std::cout << "[psynet] Loaded " << server.closed_room_count()
                      << " closed-room entries from " << closed_rooms_path << "\n";
        } else {
            std::cout << "[psynet] Watching closed rooms path " << closed_rooms_path
                      << " (file missing or not readable yet; will hot-reload when it is)\n";
        }
    }
    if (!server.start(port)) {
        std::cerr << "[psynet] Failed to bind UDP port " << port << "\n";
        return 1;
    }

    std::cout << "[psynet] Listening on UDP " << server.local_port();
    if (!server.server_label().empty()) {
        std::cout << " | Name: " << server.server_label();
    }
    std::cout << " | Max rooms: " << max_rooms << " (Ctrl+C to stop)\n";
    std::cout << "[psynet] Games:";
    for (const auto& rule : server.games()) {
        std::cout << " " << rule.id << " (up to " << server.room_limit(rule.id) << " rooms"
                  << (server.official_only(rule.id) ? ", listing official releases only)" : ")");
    }
    std::cout << "\n";
    for (const auto& rule : server.games()) {
        if (!psynet::find_known_game(rule.id)) {
            std::cerr << "[psynet] Warning: game '" << rule.id
                      << "' is not in the built-in registry (games.json); serving it anyway.\n"
                      << "[psynet] To add it, see https://github.com/coreydwillis/psynet-server/blob/main/CONTRIBUTING.md\n";
        }
    }
    if (!server.motd().empty()) {
        std::cout << "[psynet] MOTD: " << server.motd() << "\n";
    }
    bool status_write_warned = false;
    if (!status_json_path.empty()) {
        if (server.write_status_json_file(status_json_path)) {
            std::cout << "[psynet] Writing live JSON status snapshots to " << status_json_path << "\n";
        } else {
            status_write_warned = true;
            std::cerr << "[psynet] Warning: failed to write JSON status snapshot to " << status_json_path << "\n";
        }
    }
    psynet::HttpStatusServer http_server;
    if (http_port != 0) {
        if (!http_server.start(
                http_bind, http_port,
                [&server]() { return server.build_status_json(); },
                [&server]() { return server.build_prometheus_metrics(); })) {
            std::cerr << "[psynet] Failed to bind HTTP status/metrics endpoint on " << http_bind << ":" << http_port << "\n";
            server.stop();
            return 1;
        }
        std::cout << "[psynet] HTTP status/metrics listening on http://" << http_server.bind_address() << ":"
                  << http_server.local_port() << " (/status, /metrics, /healthz)\n";
    }
    std::cout.flush();

    std::size_t last_rooms = 0;
    auto last_json_write = std::chrono::steady_clock::now();
    while (g_keep_running.load()) {
        const std::size_t handled = server.poll_once();
        const bool http_active = http_server.poll_once();
        const std::size_t rooms = server.active_room_count();
        const auto now = std::chrono::steady_clock::now();
        const bool rooms_changed = (rooms != last_rooms);
        if (rooms_changed) {
            last_rooms = rooms;
            std::cout << "[psynet] Active rooms: " << rooms << "\n";
            std::cout.flush();
        }
        if (!status_json_path.empty() &&
            (rooms_changed || std::chrono::duration_cast<std::chrono::seconds>(now - last_json_write).count() >= 5)) {
            if (server.write_status_json_file(status_json_path)) {
                status_write_warned = false;
            } else if (!status_write_warned) {
                status_write_warned = true;
                std::cerr << "[psynet] Warning: failed to write JSON status snapshot to " << status_json_path << "\n";
            }
            last_json_write = now;
        }
        // Keep draining while datagrams or HTTP traffic are waiting; otherwise block in poll().
        if (handled == 0 && !http_active) server.wait_readable(http_server.is_running() ? 25 : 100);
    }

    http_server.stop();
    server.stop();
    if (!status_json_path.empty()) {
        server.write_status_json_file(status_json_path);
    }
    std::cout << "[psynet] Shutdown complete.\n";
    return 0;
}

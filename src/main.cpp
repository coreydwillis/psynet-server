#include "psynet/relay_server.h"

#include <atomic>
#include <charconv>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <fstream>
#include <exception>
#include <iostream>
#include <random>
#include <string>
#include <thread>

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

} // namespace

int main(int argc, char** argv) {
    std::uint16_t port = psynet::RelayServer::kDefaultPort;
    std::string blocklist_path;
    const char* privacy = setting("PRIVATE_ONLY");
    bool private_only = privacy && std::string(privacy) == "1";
    std::string banlist_path;
    std::string server_name;
    std::string motd;
    std::string games;
    std::string status_json_path;
    std::string config_path;
    bool run_health_check = false;
    std::string health_check_target;
    std::size_t max_rooms = psynet::RelayServer::kMaxRooms;

    // Precedence: --config defaults < environment variables < CLI flags
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if ((arg == "--config" || arg == "-c") && i + 1 < argc) {
            config_path = argv[++i];
        }
    }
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
                const int parsed = std::atoi(v.c_str());
                if (parsed >= 1 && parsed <= 65535) port = static_cast<std::uint16_t>(parsed);
            } else if (k == "name" || k == "server_name") {
                server_name = v;
            } else if (k == "games") {
                games = v;
            } else if (k == "motd") {
                motd = v;
            } else if (k == "status_json") {
                status_json_path = v;
            } else if (k == "blocklist") {
                blocklist_path = v;
            } else if (k == "banlist") {
                banlist_path = v;
            } else if (k == "max_rooms") {
                const int parsed = std::atoi(v.c_str());
                if (parsed >= 1 && parsed <= 1024) max_rooms = static_cast<std::size_t>(parsed);
            }
        }
    }

    // Optional environment overrides (ideal for Docker / systemd / Fly.io)
    if (const char* v = setting("PORT")) {
        const int parsed = std::atoi(v);
        if (parsed >= 1 && parsed <= 65535) port = static_cast<std::uint16_t>(parsed);
    }
    if (const char* v = setting("NAME")) server_name = v;
    if (const char* v = setting("GAMES")) games = v;
    if (const char* v = setting("MOTD")) motd = v;
    if (const char* v = setting("STATUS_JSON")) status_json_path = v;
    if (const char* v = setting("BLOCKLIST")) blocklist_path = v;
    if (const char* v = setting("BANLIST")) banlist_path = v;
    std::size_t relay_room_kbps = 0;
    if (const char* v = setting("RELAY_ROOM_KBPS")) {
        const int parsed = std::atoi(v);
        if (parsed >= 4 && parsed <= 1048576) relay_room_kbps = static_cast<std::size_t>(parsed);
    }
    std::size_t relay_total_kbps = 0;
    if (const char* v = setting("RELAY_TOTAL_KBPS")) {
        const std::string text = v;
        const auto parsed = std::from_chars(text.data(), text.data() + text.size(), relay_total_kbps);
        if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() || relay_total_kbps < 4 ||
            relay_total_kbps > 16777216) {
            std::cerr << "[psynet] Invalid PSYNET_RELAY_TOTAL_KBPS: '" << text << "' (expected 4 to 16777216)\n";
            return 1;
        }
    }
    if (const char* v = setting("MAX_ROOMS")) {
        const int parsed = std::atoi(v);
        if (parsed >= 1 && parsed <= 1024) max_rooms = static_cast<std::size_t>(parsed);
    }

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if ((arg == "--config" || arg == "-c") && i + 1 < argc) {
            ++i; // Already loaded above
        } else if ((arg == "--port" || arg == "-p") && i + 1 < argc) {
            const int parsed = std::atoi(argv[++i]);
            if (parsed >= 1 && parsed <= 65535) {
                port = static_cast<std::uint16_t>(parsed);
            }
        } else if ((arg == "--name" || arg == "-n") && i + 1 < argc) {
            server_name = argv[++i];
        } else if ((arg == "--games" || arg == "-g") && i + 1 < argc) {
            games = argv[++i];
        } else if (arg == "--motd" && i + 1 < argc) {
            motd = argv[++i];
        } else if (arg == "--status-json" && i + 1 < argc) {
            status_json_path = argv[++i];
        } else if (arg == "--max-rooms" && i + 1 < argc) {
            const int parsed = std::atoi(argv[++i]);
            if (parsed >= 1 && parsed <= 1024) max_rooms = static_cast<std::size_t>(parsed);
        } else if (arg == "--private-only") {
            private_only = true;
        } else if ((arg == "--blocklist" || arg == "-b") && i + 1 < argc) {
            blocklist_path = argv[++i];
        } else if (arg == "--banlist" && i + 1 < argc) {
            banlist_path = argv[++i];
        } else if (arg == "--health-check") {
            run_health_check = true;
            if (i + 1 < argc && argv[i + 1][0] != '\0' && argv[i + 1][0] != '-') {
                health_check_target = argv[++i];
            }
        } else if (arg == "--help" || arg == "-h") {
            std::cout << "psynet_server - UDP room directory and relay for one or more games\n"
                      << "Usage: psynet_server [port] [--port 27779] [--name \"My Server\"]\n"
                      << "                     [--games \"psychonauts, dcote:32\"] (default: psychonauts)\n"
                      << "                     [--motd \"Welcome!\"] [--status-json /tmp/psynet-status.json]\n"
                      << "                     [--max-rooms 256] [--private-only] [--blocklist /path/wordlist.txt]\n"
                      << "                     [--banlist /path/banned-ips.txt]\n"
                      << "                     [--config /etc/psynet.ini]\n"
                      << "                     [--health-check 127.0.0.1:27779]\n";
            return 0;
        } else if (!arg.empty() && arg[0] >= '0' && arg[0] <= '9') {
            const int parsed = std::atoi(arg.c_str());
            if (parsed >= 1 && parsed <= 65535) {
                port = static_cast<std::uint16_t>(parsed);
            }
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
            const int parsed = std::atoi(host.substr(colon + 1).c_str());
            if (parsed >= 1 && parsed <= 65535) hc_port = static_cast<std::uint16_t>(parsed);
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
        const std::string req = "PSYRELAY1|STATS";
        probe.send_to(psynet::Endpoint{ip, hc_port}, std::vector<std::uint8_t>(req.begin(), req.end()));
        psynet::ReceivedDatagram d{};
        for (int attempt = 0; attempt < 150; ++attempt) {
            if (probe.poll_receive(d)) {
                const std::string reply(reinterpret_cast<const char*>(d.payload.data()), d.payload.size());
                if (reply.rfind("PSYRELAY1|STATS|", 0) == 0) {
                    std::cout << reply << "\n";
                    return 0;
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        std::cerr << "[psynet] Health check failed: no response from " << ip << ":" << hc_port << "\n";
        return 1;
    }

    std::signal(SIGINT, handle_signal);
    std::signal(SIGTERM, handle_signal);

    try {
        (void)std::random_device{}();
    } catch (const std::exception& error) {
        std::cerr << "[psynet] The system has no source of randomness: " << error.what() << "\n";
        return 1;
    }
    psynet::RelayServer server;
    server.set_max_rooms(max_rooms);
    if (relay_room_kbps) server.set_relay_room_bytes_per_sec(relay_room_kbps * 1024);
    if (relay_total_kbps) server.set_relay_total_bytes_per_sec(relay_total_kbps * 1024);
    std::string games_error;
    if (!games.empty() && !server.set_games(games, games_error)) {
        std::cerr << "[psynet] Invalid games setting: " << games_error << "\n";
        return 1;
    }
    server.set_private_only(private_only);
    if (!server_name.empty()) {
        server.set_server_label(server_name);
    }
    if (!motd.empty()) {
        server.set_motd(motd);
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
        } else {
            std::cout << "[psynet] Watching IP banlist path " << banlist_path
                      << " (file not present yet; will hot-reload when created)\n";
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
        std::cout << " " << rule.id << " (up to " << server.room_limit(rule.id) << " rooms)";
    }
    std::cout << "\n";
    if (!server.motd().empty()) {
        std::cout << "[psynet] MOTD: " << server.motd() << "\n";
    }
    if (!status_json_path.empty()) {
        server.write_status_json_file(status_json_path);
        std::cout << "[psynet] Writing live JSON status snapshots to " << status_json_path << "\n";
    }
    std::cout.flush();

    std::size_t last_rooms = 0;
    auto last_json_write = std::chrono::steady_clock::now();
    while (g_keep_running.load()) {
        const std::size_t handled = server.poll_once();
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
            server.write_status_json_file(status_json_path);
            last_json_write = now;
        }
        // Keep going while datagrams are waiting; rest briefly only when the socket is idle.
        if (handled == 0) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }

    server.stop();
    if (!status_json_path.empty()) {
        server.write_status_json_file(status_json_path);
    }
    std::cout << "[psynet] Shutdown complete.\n";
    return 0;
}

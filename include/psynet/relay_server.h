#pragma once

// UDP room directory and fallback relay for one or more games.
// docs/protocol.md describes every message. Every room belongs to one game.

#include "psynet/content_filter.h"
#include "psynet/games.h"
#include "psynet/udp_transport.h"

#include <algorithm>
#include <chrono>
#include <charconv>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <sstream>
#include <random>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace psynet {

// Bytes used in the current second.
struct ByteBudget {
    std::chrono::steady_clock::time_point window{};
    std::size_t used = 0;

    bool take(std::size_t bytes, std::size_t limit) {
        const auto now = std::chrono::steady_clock::now();
        if (now - window >= std::chrono::seconds(1)) {
            window = now;
            used = 0;
        }
        if (used + bytes > limit) return false;
        used += bytes;
        return true;
    }
};

struct RelayClientEntry {
    Endpoint endpoint{};
    std::chrono::steady_clock::time_point last_seen{};
    std::string host_id{}; // the connection ID the host sees, picked by this server
    bool answered = false; // the host answered, so it receives what is sent to it
    bool talking = false;  // the player answered the host
    bool joined = false;   // the host accepted that answer
    std::uint64_t opened = 0;
    ByteBudget sent{};
};

struct RelayRoom {
    std::string room_code;
    std::string game;
    std::uint32_t version = 0; // the game's protocol number
    Endpoint host_endpoint{};
    std::uint8_t player_count = 1;
    std::uint8_t max_players = 16;
    std::string gamemode = "coop";
    std::string host_level = "CAMA";
    std::string host_name = "Host";
    std::string server_name;
    bool is_public = true;
    bool has_password = false;
    std::unordered_map<std::string, RelayClientEntry> routes; // by the player's connection ID
    std::unordered_map<std::string, std::string> host_ids;    // the host's connection ID to the player's
    std::chrono::steady_clock::time_point last_heartbeat{};
    ByteBudget relayed;
    ByteBudget join_requests; // apart, so a rush of them can't slow the players
    unsigned host_ping_ms = 0; // host to this server, as the host measured it. 0 when it hasn't said
};

// Someone in a game's main menu who other players there can see. `state` is the game's own text,
// such as a position, and the server only passes it on.
struct MenuPlayer {
    std::string id;
    std::string game;
    std::uint32_t version = 0;
    std::string name;
    std::string state; // empty for someone who only watches
    std::uint64_t joined = 0;
    std::chrono::steady_clock::time_point last_seen{};
    std::chrono::steady_clock::time_point last_reply{};
};

class RelayServer {
public:
    static constexpr std::uint16_t kDefaultPort = 27779;
    static constexpr std::size_t kMaxRooms = 256;
    static constexpr std::size_t kMaxRoomsPerIp = 8;
    static constexpr std::size_t kMaxRoomsPerSubnet = 32; // per IPv4 /24
    static constexpr std::size_t kMaxRoutesPerIpPerRoom = 8;
    static constexpr std::size_t kMaxRoutesPerRoom = 32;
    static constexpr std::size_t kMaxTrackedIps = 4096;
    static constexpr std::size_t kMaxReplyBytesPerIp = 16 * 1024; // per second
    static constexpr std::size_t kDefaultRelayRoomBytesPerSec = 2 * 1024 * 1024;
    static constexpr std::size_t kDefaultRelayTotalBytesPerSec = 64 * 1024 * 1024;
    static constexpr std::size_t kMaxListResults = 64;
    static constexpr std::size_t kMaxMenuPlayers = 256;
    static constexpr std::size_t kMaxMenuPlayersPerIp = 4;
    static constexpr std::size_t kMenuPlayersShown = 6;
    static constexpr std::size_t kMaxMenuState = 96;
    static constexpr std::size_t kMenuBytesPerSec = 96 * 1024; // apart from the directory's own budget
    static constexpr std::size_t kDefaultControlRatePerSec = 40;
    static constexpr std::size_t kDefaultRelayRatePerSec = 400;
    static constexpr std::size_t kMaxControlPacketBytes = 512;
    static constexpr std::size_t kMaxRelayPacketBytes = 2048;
    static constexpr std::size_t kMaxPendingPerRoom = 64; // players still joining, beside kMaxRoutesPerRoom who have
    static constexpr std::size_t kPendingRouteBytesPerSec = 16 * 1024;
    static constexpr std::size_t kJoinRequestBytesPerSec = 64 * 1024; // per room

    bool start(std::uint16_t port = kDefaultPort) {
        started_at_ = std::chrono::steady_clock::now();
        relayed_packets_ = 0;
        rate_limited_drops_ = 0;
        relay_rate_limited_drops_ = 0;
        oversized_drops_ = 0;
        ip_rate_windows_.clear();
        relay_rate_windows_.clear();
        reply_windows_.clear();
        list_proofs_.clear();
        control_send_window_ = {};
        control_send_bytes_ = 0;
        unproven_send_bytes_ = 0;
        return transport_.bind(port);
    }

    void stop() {
        transport_.close();
        rooms_.clear();
        menu_.clear();
        ip_rate_windows_.clear();
        relay_rate_windows_.clear();
        reply_windows_.clear();
        list_proofs_.clear();
    }

    std::uint16_t local_port() const { return transport_.local_port(); }
    std::size_t active_room_count() const { return rooms_.size(); }
    std::size_t menu_player_count() const { return menu_.size(); }
    std::uint64_t relayed_packet_count() const { return relayed_packets_; }
    std::uint64_t rate_limited_drop_count() const { return rate_limited_drops_; }
    std::uint64_t relay_rate_limited_drop_count() const { return relay_rate_limited_drops_; }
    std::uint64_t oversized_drop_count() const { return oversized_drops_; }

    void set_room_ttl_seconds(float ttl_sec) { room_ttl_sec_ = ttl_sec; }
    void set_route_quiet_time(std::chrono::milliseconds time) { route_quiet_ = time; }
    void set_control_rate_limit(std::size_t max_per_sec) {
        max_control_per_sec_ = std::max<std::size_t>(1, max_per_sec);
    }
    void set_relay_rate_limit(std::size_t max_per_sec) {
        max_relay_per_sec_ = std::max<std::size_t>(1, max_per_sec);
    }
    // Relayed bytes per second that one room may use, so the relay can't be used as a free tunnel.
    void set_relay_room_bytes_per_sec(std::size_t bytes) {
        relay_room_bytes_per_sec_ = std::max<std::size_t>(4096, bytes);
    }
    // Relayed bytes per second for all rooms together.
    void set_relay_total_bytes_per_sec(std::size_t bytes) {
        relay_total_bytes_per_sec_ = std::max<std::size_t>(4096, bytes);
    }
    void set_server_label(const std::string& label) {
        server_label_ = sanitize_field(label, 48);
    }
    const std::string& server_label() const { return server_label_; }
    void set_motd(const std::string& motd) {
        motd_ = sanitize_field(motd, 120);
    }
    const std::string& motd() const { return motd_; }
    void set_max_rooms(std::size_t max_rooms) {
        max_rooms_ = std::max<std::size_t>(1, std::min<std::size_t>(kMaxTotalRooms, max_rooms));
    }
    // Only these games can register or list rooms.
    bool set_games(std::string_view text, std::string& error) { return parse_games(text, games_, error); }
    const std::vector<GameRule>& games() const { return games_; }
    bool serves(std::string_view game) const { return find_game(game) != nullptr; }
    std::size_t room_limit(std::string_view game) const {
        const GameRule* rule = find_game(game);
        if (!rule) return 0;
        if (rule->max_rooms) return std::min(rule->max_rooms, max_rooms_);
        return std::max<std::size_t>(1, max_rooms_ / games_.size());
    }
    bool load_blocklist_file(const std::string& path) {
        blocklist_path_ = path;
        std::error_code ec;
        const auto mtime = std::filesystem::last_write_time(path, ec);
        if (!ec) {
            blocklist_mtime_ = mtime;
            blocklist_has_mtime_ = true;
        } else {
            blocklist_has_mtime_ = false;
        }
        return content_filter_.load_from_file(path);
    }
    void set_private_only(bool value) { private_only_ = value; }
    void load_blocklist_text(const std::string& text) { content_filter_.load_from_text(text); }
    std::size_t blocklist_size() const { return content_filter_.size(); }

    bool load_ip_banlist_file(const std::string& path) {
        banlist_path_ = path;
        std::error_code ec;
        const auto mtime = std::filesystem::last_write_time(path, ec);
        if (!ec) {
            banlist_mtime_ = mtime;
            banlist_has_mtime_ = true;
        } else {
            banlist_has_mtime_ = false;
        }
        std::ifstream in(path);
        if (!in.is_open()) return false;
        std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        load_ip_banlist_text(text);
        return true;
    }

    void load_ip_banlist_text(const std::string& text) {
        banned_ips_.clear();
        std::size_t pos = 0;
        while (pos < text.size()) {
            const std::size_t nl = text.find('\n', pos);
            std::string line = (nl == std::string::npos) ? text.substr(pos) : text.substr(pos, nl - pos);
            const std::size_t hash = line.find('#');
            if (hash != std::string::npos) line = line.substr(0, hash);
            const std::size_t first = line.find_first_not_of(" \t\r\n");
            if (first != std::string::npos) {
                const std::size_t last = line.find_last_not_of(" \t\r\n");
                std::string entry = line.substr(first, last - first + 1);
                const std::size_t sp = entry.find_first_of(" \t");
                if (sp != std::string::npos) entry = entry.substr(0, sp);
                if (!entry.empty()) {
                    banned_ips_.insert(entry);
                }
            }
            if (nl == std::string::npos) break;
            pos = nl + 1;
        }
    }

    void ban_ip(const std::string& ip) {
        const std::size_t first = ip.find_first_not_of(" \t\r\n");
        if (first == std::string::npos) return;
        const std::size_t last = ip.find_last_not_of(" \t\r\n");
        banned_ips_.insert(ip.substr(first, last - first + 1));
    }

    void unban_ip(const std::string& ip) {
        banned_ips_.erase(ip);
    }

    std::size_t banned_ip_count() const { return banned_ips_.size(); }

    // Builds an RFC 8259 JSON status snapshot for web dashboards & Discord bots (#68).
    std::string build_status_json() const {
        std::size_t public_count = 0;
        std::size_t total_players = 0;
        for (const auto& [_, room] : rooms_) {
            if (room.is_public) ++public_count;
            total_players += room.player_count;
        }
        const auto uptime = std::max<long long>(
            0,
            static_cast<long long>(std::chrono::duration_cast<std::chrono::seconds>(
                                       std::chrono::steady_clock::now() - started_at_)
                                       .count()));
        std::ostringstream oss;
        oss << "{\n"
            << "  \"server_name\": \"" << escape_json(server_label_) << "\",\n"
            << "  \"motd\": \"" << escape_json(motd_) << "\",\n"
            << "  \"port\": " << transport_.local_port() << ",\n"
            << "  \"uptime_sec\": " << uptime << ",\n"
            << "  \"public_rooms\": " << public_count << ",\n"
            << "  \"total_rooms\": " << rooms_.size() << ",\n"
            << "  \"max_rooms\": " << max_rooms_ << ",\n"
            << "  \"total_players\": " << total_players << ",\n"
            << "  \"relayed_packets\": " << relayed_packets_ << ",\n"
            << "  \"rate_limited_drops\": " << (rate_limited_drops_ + relay_rate_limited_drops_) << ",\n"
            << "  \"banned_ips\": " << banned_ips_.size() << ",\n"
            << "  \"games\": [";
        for (std::size_t i = 0; i < games_.size(); ++i) {
            const auto [listed, total] = count_rooms(games_[i].id);
            oss << (i ? ", " : "") << "{\"id\": \"" << games_[i].id << "\", \"public_rooms\": " << listed
                << ", \"total_rooms\": " << total << ", \"max_rooms\": " << room_limit(games_[i].id) << "}";
        }
        oss << "],\n"
            << "  \"rooms\": [";
        bool first = true;
        for (const auto& [_, room] : rooms_) {
            if (!room.is_public) continue;
            if (!first) oss << ",";
            first = false;
            oss << "\n    {"
                << "\"code\": \"" << escape_json(room.room_code) << "\", "
                << "\"game\": \"" << room.game << "\", "
                << "\"version\": " << room.version << ", "
                << "\"name\": \"" << escape_json(room.server_name) << "\", "
                << "\"host\": \"" << escape_json(room.host_name) << "\", "
                << "\"gamemode\": \"" << escape_json(room.gamemode) << "\", "
                << "\"level\": \"" << escape_json(room.host_level) << "\", "
                << "\"players\": " << static_cast<unsigned>(room.player_count) << ", "
                << "\"max_players\": " << static_cast<unsigned>(room.max_players) << ", "
                << "\"has_password\": " << (room.has_password ? "true" : "false")
                << "}";
        }
        if (!first) oss << "\n  ";
        oss << "]\n}\n";
        return oss.str();
    }

    bool write_status_json_file(const std::string& path) const {
        if (path.empty()) return false;
        const std::filesystem::path dst(path);
        const std::filesystem::path tmp(path + ".tmp");
        std::error_code ec;
        if (dst.has_parent_path()) {
            std::filesystem::create_directories(dst.parent_path(), ec);
        }
        {
            std::ofstream ofs(tmp, std::ios::binary | std::ios::trunc);
            if (!ofs.is_open()) return false;
            const std::string body = build_status_json();
            ofs.write(body.data(), static_cast<std::streamsize>(body.size()));
            if (!ofs.good()) return false;
        }
        std::filesystem::rename(tmp, dst, ec);
        if (ec) {
            std::error_code ec2;
            std::filesystem::remove(dst, ec2);
            ec.clear();
            std::filesystem::rename(tmp, dst, ec);
        }
        if (ec) {
            std::error_code ec3;
            std::filesystem::remove(tmp, ec3);
            return false;
        }
        return true;
    }

    // Processes all queued UDP datagrams and evicts expired rooms.
    std::size_t poll_once() {
        check_hot_reload();
        std::size_t processed = 0;
        ReceivedDatagram dgram;
        while (processed < 256 && transport_.poll_receive(dgram)) {
            ++processed;
            handle_datagram(dgram);
        }
        evict_stale_rooms();
        return processed;
    }

private:
    struct IpRateWindow {
        std::chrono::steady_clock::time_point window_start;
        std::size_t count = 0;
        bool warned = false;
    };

    const GameRule* find_game(std::string_view id) const {
        const auto it = std::find_if(games_.begin(), games_.end(), [&](const GameRule& g) { return g.id == id; });
        return it == games_.end() ? nullptr : &*it;
    }

    // Public and total rooms of one game.
    std::pair<std::size_t, std::size_t> count_rooms(std::string_view game) const {
        std::size_t listed = 0, total = 0;
        for (const auto& [_, room] : rooms_) {
            if (room.game != game) continue;
            ++total;
            if (room.is_public) ++listed;
        }
        return {listed, total};
    }

    static bool read_version(std::string_view input, std::uint32_t& value) {
        const auto result = std::from_chars(input.data(), input.data() + input.size(), value);
        return result.ec == std::errc{} && result.ptr == input.data() + input.size() && value > 0;
    }

    // `proven` marks answers to an address that has answered a challenge. Answers to unproven
    // addresses, which a spoofed sender can ask for, may use only half of the server's budget,
    // so they can't crowd out room lists. Every address also has its own budget.
    void send_text(UdpTransport& tx, const Endpoint& to, const std::string& text, bool proven = false) {
        const auto now = std::chrono::steady_clock::now();
        if (now - control_send_window_ >= std::chrono::seconds(1)) {
            control_send_window_ = now;
            control_send_bytes_ = 0;
            unproven_send_bytes_ = 0;
        }
        // Include IPv4 and UDP headers in the directory-wide response budget.
        constexpr std::size_t max_bytes = 128 * 1024;
        constexpr std::size_t max_unproven_bytes = max_bytes / 2;
        constexpr std::size_t packet_overhead = 28;
        const std::size_t cost = text.size() + packet_overhead;
        if (cost > max_bytes - control_send_bytes_) return;
        if (!proven && cost > max_unproven_bytes - std::min(unproven_send_bytes_, max_unproven_bytes)) return;
        IpRateWindow* w = rate_window(reply_windows_, to.ip, now);
        if (!w) return;
        if (cost > kMaxReplyBytesPerIp - std::min(w->count, kMaxReplyBytesPerIp)) return;
        w->count += cost;
        control_send_bytes_ += cost;
        if (!proven) unproven_send_bytes_ += cost;
        tx.send_to(to, {text.begin(), text.end()});
    }

    // Finds or adds the one-second window for an address. When the table is full of live
    // windows (many addresses at once, often spoofed), new addresses are refused until it
    // drains, instead of clearing everyone's limits.
    static IpRateWindow* rate_window(std::unordered_map<std::string, IpRateWindow>& table, const std::string& ip,
                                     std::chrono::steady_clock::time_point now) {
        auto it = table.find(ip);
        if (it == table.end()) {
            if (table.size() >= kMaxTrackedIps) {
                std::erase_if(table, [now](const auto& entry) {
                    return now - entry.second.window_start >= std::chrono::seconds(2);
                });
                if (table.size() >= kMaxTrackedIps) return nullptr;
            }
            it = table.emplace(ip, IpRateWindow{now, 0, false}).first;
        }
        if (now - it->second.window_start >= std::chrono::seconds(1)) {
            it->second.window_start = now;
            it->second.count = 0;
            it->second.warned = false;
        }
        return &it->second;
    }

    static std::string subnet_of(const std::string& ip) {
        const std::size_t dot = ip.rfind('.');
        return dot == std::string::npos ? ip : ip.substr(0, dot);
    }

    static std::vector<std::string> split_fields(const std::string& line) {
        std::vector<std::string> out;
        std::size_t start = 0;
        while (start <= line.size()) {
            const std::size_t bar = line.find('|', start);
            if (bar == std::string::npos) {
                out.push_back(line.substr(start));
                break;
            }
            out.push_back(line.substr(start, bar - start));
            start = bar + 1;
        }
        return out;
    }

    static std::size_t joined_count(const RelayRoom& room) {
        return static_cast<std::size_t>(std::count_if(room.routes.begin(), room.routes.end(),
                                                      [](const auto& entry) { return entry.second.joined; }));
    }

    static void close_route(RelayRoom& room, std::unordered_map<std::string, RelayClientEntry>::iterator route) {
        room.host_ids.erase(route->second.host_id);
        room.routes.erase(route);
    }

    std::string random_id() {
        std::string id;
        for (int i = 0; i < 4; ++i) {
            const std::uint32_t part = random_();
            for (int shift = 0; shift < 32; shift += 8) id.push_back(static_cast<char>(part >> shift & 0xff));
        }
        return id;
    }

    static bool read_player_count(std::string_view input, unsigned& value) {
        const auto result = std::from_chars(input.data(), input.data() + input.size(), value);
        return result.ec == std::errc{} && result.ptr == input.data() + input.size() && value <= 16;
    }

    static bool is_valid_room_code(const std::string& code) {
        if (code.empty() || code.size() > 32) return false;
        for (unsigned char c : code) {
            const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                            (c >= '0' && c <= '9') || c == '-' || c == '_';
            if (!ok) return false;
        }
        return true;
    }

    static std::string sanitize_field(const std::string& in, std::size_t max_len) {
        std::string out;
        out.reserve(std::min(in.size(), max_len));
        for (unsigned char c : in) {
            if (out.size() >= max_len) break;
            if (c < 0x20 || c == 0x7F || c == '|') continue;
            out.push_back(static_cast<char>(c));
        }
        return out;
    }

    static std::string escape_json(const std::string& in) {
        std::string out;
        out.reserve(in.size() + 8);
        for (unsigned char c : in) {
            if (c == '"') out += "\\\"";
            else if (c == '\\') out += "\\\\";
            else if (c == '\b') out += "\\b";
            else if (c == '\f') out += "\\f";
            else if (c == '\n') out += "\\n";
            else if (c == '\r') out += "\\r";
            else if (c == '\t') out += "\\t";
            else if (c < 0x20 || c == 0x7F) continue;
            else out.push_back(static_cast<char>(c));
        }
        return out;
    }

    // PSY2 | type | code length | code | opaque 16-byte connection id | payload.
    // Every connection gets its own route. Never broadcast encrypted frames.
    void route_frame(const ReceivedDatagram& d) {
        const auto& p = d.payload;
        if (p.size() < 23 || p.size() > kMaxRelayPacketBytes + 128 ||
            p[5] > 32 || p.size() < 22u + p[5]) return;
        const bool request = p[4] == 'Q';
        if (request && p.size() != 22u + p[5]) return;
        if (request ? !check_control_rate_limit(d.from) : !check_relay_rate_limit(d.from)) return;
        std::string code(p.begin()+6, p.begin()+6+p[5]);
        if (!is_valid_room_code(code)) return;
        auto it = rooms_.find(code);
        if (it == rooms_.end()) {
            if (request) send_text(transport_, d.from, "PSYRELAY1|NOTFOUND|" + code);
            return;
        }
        auto& room = it->second;
        const auto id_at = p.begin() + 6 + p[5];
        const std::string id(id_at, id_at + 16);
        auto& routes = room.routes;
        auto now = std::chrono::steady_clock::now();
        // The host sees this server's own random ID for each player. When it uses that ID, it really
        // is at its address. The ID means nothing to the games, and each side only ever sees one.
        const auto forward = [&](const Endpoint& to, const std::string& as) {
            auto frame = p;
            std::copy(as.begin(), as.end(), frame.begin() + 6 + p[5]);
            transport_.send_to(to, frame);
        };
        if (d.from == room.host_endpoint) {
            if (p[4] != 'K' && p[4] != 'D') return;
            const auto known = room.host_ids.find(id);
            if (known == room.host_ids.end()) return;
            const auto route = routes.find(known->second);
            if (route == routes.end() || !take_room_relay_budget(room, p.size())) return;
            route->second.answered = true;
            if (p[4] == 'D' && route->second.talking && !route->second.joined && joined_count(room) < kMaxRoutesPerRoom)
                route->second.joined = true;
            forward(route->second.endpoint, route->first);
        } else {
            if (request && !routes.count(id)) {
                // One address can hold only a few of a room's join slots, so it can't fill them all.
                std::size_t from_ip = 0;
                auto quietest = routes.end();
                for (auto r = routes.begin(); r != routes.end(); ++r) {
                    if (r->second.endpoint.ip != d.from.ip) continue;
                    ++from_ip;
                    if (quietest == routes.end() || r->second.last_seen < quietest->second.last_seen) quietest = r;
                }
                // Someone who left or lost their connection makes room for the next player there.
                if (from_ip >= kMaxRoutesPerIpPerRoom && now - quietest->second.last_seen > route_quiet_) {
                    close_route(room, quietest);
                    --from_ip;
                }
                const std::size_t joined = joined_count(room);
                if (from_ip >= kMaxRoutesPerIpPerRoom || joined >= kMaxRoutesPerRoom) {
                    send_text(transport_, d.from, "PSYRELAY1|ROOM_BUSY|" + code);
                    return;
                }
                // Unfinished joins can't keep players out: the oldest one makes room.
                if (routes.size() - joined >= kMaxPendingPerRoom) {
                    auto oldest = routes.end();
                    for (auto r = routes.begin(); r != routes.end(); ++r) {
                        if (!r->second.joined && (oldest == routes.end() || r->second.opened < oldest->second.opened)) oldest = r;
                    }
                    close_route(room, oldest);
                }
                RelayClientEntry entry{d.from, now};
                entry.host_id = random_id();
                entry.opened = ++routes_opened_;
                room.host_ids[entry.host_id] = id;
                routes.emplace(id, std::move(entry));
            }
            auto route = routes.find(id);
            if (route == routes.end() || !(route->second.endpoint == d.from)) return;
            if (!request && p[4] != 'R' && p[4] != 'D') return;
            // A real host answers a join first. Until it does, nothing else is sent to its address.
            if (!request && !route->second.answered) return;
            route->second.last_seen = now; // still here, even when the room is over its budget
            if (!request) route->second.talking = true;
            if (!take_player_budget(room, route->second, static_cast<char>(p[4]), p.size())) return;
            forward(room.host_endpoint, route->second.host_id);
        }
        ++relayed_packets_;
    }

    struct ListProof {
        std::string token;
        std::chrono::steady_clock::time_point expires;
    };

    // `fields` counts the command's own fields; the challenge token follows them.
    bool allow_listing(const Endpoint& from, const std::vector<std::string>& parts,
                       std::size_t fields) {
        const std::string key = from.ip + ":" + std::to_string(from.port);
        const auto now = std::chrono::steady_clock::now();
        auto existing = list_proofs_.find(key);
        if (parts.size() == fields + 1) {
            if (existing == list_proofs_.end() || existing->second.expires <= now ||
                existing->second.token != parts[fields]) return false;
            list_proofs_.erase(existing);
            return true;
        }
        if (parts.size() != fields) return false;
        if (existing == list_proofs_.end() || existing->second.expires <= now) {
            if (list_proofs_.size() >= 512) {
                std::erase_if(list_proofs_, [now](const auto& entry) {
                    return entry.second.expires <= now;
                });
                if (list_proofs_.size() >= 512) return false;
            }
            try {
                std::ostringstream token;
                token << random_() << "-" << random_();
                existing = list_proofs_.insert_or_assign(key, ListProof{
                    token.str(), now + std::chrono::seconds(3)
                }).first;
            } catch (const std::exception&) {
                return false;
            }
        }
        send_text(transport_, from, "PSYRELAY1|LIST_CHALLENGE|" + existing->second.token);
        return false;
    }

    void handle_datagram(const ReceivedDatagram& dgram) {
        if (banned_ips_.count(dgram.from.ip) > 0) {
            return;
        }
        if (dgram.payload.size() >= 4 && std::memcmp(dgram.payload.data(), "PSY2", 4) == 0) {
            route_frame(dgram);
            return;
        }
        if (dgram.payload.size() < 10 || std::memcmp(dgram.payload.data(), "PSYRELAY1|", 10) != 0) return;

        if (dgram.payload.size() > kMaxControlPacketBytes) {
            ++oversized_drops_;
            return;
        }

        if (!check_control_rate_limit(dgram.from)) {
            return;
        }

        const std::string text(reinterpret_cast<const char*>(dgram.payload.data()), dgram.payload.size());
        const auto parts = split_fields(text);
        if (parts.size() < 2 || parts[0] != "PSYRELAY1") {
            return;
        }

        const std::string& cmd = parts[1];
        if (cmd == "REGISTER3" && parts.size() >= 3) {
            const std::string& code = parts[2];
            if (!is_valid_room_code(code)) return;

            if (parts.size() != 13 || !valid_public_name(parts[7], 32) || !valid_public_name(parts[10], 48) ||
                (parts[8] != "0" && parts[8] != "1") || (parts[9] != "0" && parts[9] != "1")) {
                send_text(transport_, dgram.from, "PSYRELAY1|INVALID_NAME|" + code);
                return;
            }
            const std::string& game = parts[11];
            unsigned players = 0;
            unsigned max_players = 0;
            std::uint32_t version = 0;
            if (!read_player_count(parts[3], players) || !read_player_count(parts[4], max_players) ||
                max_players == 0 || players > max_players || !is_valid_room_code(parts[5]) ||
                parts[5].size() > 24 || !is_valid_room_code(parts[6]) || parts[6].size() > 16 ||
                !is_valid_game_id(game) || !read_version(parts[12], version)) {
                send_text(transport_, dgram.from, "PSYRELAY1|INVALID_ROOM|" + code);
                return;
            }
            if (!serves(game)) {
                send_text(transport_, dgram.from, "PSYRELAY1|UNSUPPORTED_GAME|" + game);
                return;
            }
            const std::string host_name = sanitize_field(parts[7], 32);
            const std::string server_name = sanitize_field(parts[10], 48);

            if (content_filter_.contains_blocked(code) ||
                content_filter_.contains_blocked(host_name) ||
                content_filter_.contains_blocked(server_name)) {
                send_text(transport_, dgram.from, "PSYRELAY1|BLOCKED_NAME|" + code);
                return;
            }

            auto existing = rooms_.find(code);
            if (existing != rooms_.end()) {
                // Only the active owner can refresh a room, and never move it to another game.
                if (!(existing->second.host_endpoint == dgram.from) || existing->second.game != game) {
                    send_text(transport_, dgram.from, "PSYRELAY1|TAKEN|" + code);
                    return;
                }
            } else {
                if (rooms_.size() >= max_rooms_ || count_rooms(game).second >= room_limit(game)) {
                    send_text(transport_, dgram.from, "PSYRELAY1|FULL");
                    return;
                }
                std::size_t ip_rooms = 0;
                std::size_t subnet_rooms = 0;
                const std::string subnet = subnet_of(dgram.from.ip);
                for (const auto& [_, r] : rooms_) {
                    if (r.host_endpoint.ip == dgram.from.ip) ++ip_rooms;
                    if (subnet_of(r.host_endpoint.ip) == subnet) ++subnet_rooms;
                }
                if (ip_rooms >= kMaxRoomsPerIp || subnet_rooms >= kMaxRoomsPerSubnet) {
                    send_text(transport_, dgram.from, "PSYRELAY1|RATE_LIMIT");
                    return;
                }
            }

            RelayRoom& room = rooms_[code];
            room.game = game;
            room.version = version;
            room.room_code = code;
            room.host_endpoint = dgram.from;
            room.player_count = static_cast<std::uint8_t>(players);
            room.max_players = static_cast<std::uint8_t>(max_players);
            room.gamemode = sanitize_field(parts[5], 24);
            room.host_level = sanitize_field(parts[6], 16);
            room.host_name = host_name.empty() ? "Host" : host_name;
            room.is_public = parts[8] == "1" && !private_only_;
            room.has_password = parts[9] == "1";
            room.server_name = server_name.empty() ? (room.host_name + "'s Lobby") : server_name;
            room.last_heartbeat = std::chrono::steady_clock::now();

            send_text(transport_, dgram.from,
                      "PSYRELAY1|REGISTERED|" + code + "|" + dgram.from.ip + "|" + std::to_string(dgram.from.port));
            return;
        }

        if (cmd == "UNREGISTER" && parts.size() >= 3) {
            if (!is_valid_room_code(parts[2])) return;
            auto it = rooms_.find(parts[2]);
            if (it != rooms_.end() && it->second.host_endpoint == dgram.from) {
                rooms_.erase(it);
            }
            return;
        }

        // How far the host is from this server, so a list can add the browser's own distance. A separate
        // command, because older servers refuse a REGISTER3 with another field.
        if (cmd == "HOST_PING" && parts.size() == 4) {
            unsigned ms = 0;
            const auto result = std::from_chars(parts[3].data(), parts[3].data() + parts[3].size(), ms);
            const auto it = rooms_.find(parts[2]);
            if (result.ec == std::errc{} && result.ptr == parts[3].data() + parts[3].size() && ms >= 1 && ms <= 5000 &&
                it != rooms_.end() && it->second.host_endpoint == dgram.from) {
                it->second.host_ping_ms = ms;
            }
            return;
        }

        if (cmd == "MENU" || cmd == "MENU_LEAVE") {
            handle_menu(dgram.from, parts);
            return;
        }

        if (cmd == "PING") {
            if (parts.size() != 3 || !is_valid_game_id(parts[2])) return;
            const std::string& game = parts[2];
            if (!serves(game)) {
                send_text(transport_, dgram.from, "PSYRELAY1|UNSUPPORTED_GAME|" + game);
                return;
            }
            const auto [listed, total] = count_rooms(game);
            std::string pong = "PSYRELAY1|PONG|" + std::to_string(listed) + "|" + std::to_string(total);
            if (!server_label_.empty() || !motd_.empty()) {
                pong += "|" + server_label_;
            }
            if (!motd_.empty()) {
                pong += "|" + motd_;
            }
            send_text(transport_, dgram.from, pong);
            return;
        }

        if (cmd == "STATS") {
            std::size_t public_count = 0;
            std::size_t client_count = 0;
            for (const auto& [_, room] : rooms_) {
                if (room.is_public) ++public_count;
                client_count += room.routes.size();
            }
            const auto uptime = std::chrono::duration_cast<std::chrono::seconds>(
                std::chrono::steady_clock::now() - started_at_).count();
            std::ostringstream oss;
            oss << "PSYRELAY1|STATS|" << std::max<long long>(0, static_cast<long long>(uptime))
                << "|" << public_count
                << "|" << rooms_.size()
                << "|" << client_count
                << "|" << relayed_packets_
                << "|" << max_rooms_
                << "|" << server_label_;
            if (!motd_.empty()) {
                oss << "|" << motd_;
            }
            send_text(transport_, dgram.from, oss.str());
            return;
        }

        if (cmd == "GAMES") {
            if (!allow_listing(dgram.from, parts, 2)) return;
            std::string reply = "PSYRELAY1|GAMES";
            for (const auto& rule : games_) {
                const auto [listed, total] = count_rooms(rule.id);
                reply += "|" + rule.id + ":" + std::to_string(listed) + ":" + std::to_string(total) + ":" +
                         std::to_string(room_limit(rule.id));
            }
            send_text(transport_, dgram.from, reply, true);
            return;
        }

        if (cmd == "LIST3") {
            if (parts.size() < 3 || !is_valid_game_id(parts[2])) return;
            const std::string& game = parts[2];
            if (!serves(game)) {
                send_text(transport_, dgram.from, "PSYRELAY1|UNSUPPORTED_GAME|" + game);
                return;
            }
            // The challenge means a spoofed address can't be flooded with rooms.
            if (!allow_listing(dgram.from, parts, 3)) return;
            std::size_t sent = 0;
            for (const auto& [_, room] : rooms_) {
                if (!room.is_public || room.game != game) continue;
                if (sent >= kMaxListResults) break;
                std::ostringstream oss;
                // The host's address is never shown
                oss << "PSYRELAY1|LOBBY|" << room.room_code << "|0.0.0.0|27777|"
                    << static_cast<unsigned>(room.player_count) << "|"
                    << static_cast<unsigned>(room.max_players) << "|"
                    << room.gamemode << "|" << room.host_level << "|" << room.host_name << "|"
                    << (room.has_password ? "1" : "0") << "|" << room.server_name << "|" << room.version;
                if (room.host_ping_ms) oss << "|" << room.host_ping_ms;
                send_text(transport_, dgram.from, oss.str(), true);
                ++sent;
            }
            send_text(transport_, dgram.from, "PSYRELAY1|LIST_END|" + std::to_string(sent), true);
        }
    }

    // MENU|game|version|name|state[|token], a few times a second. The first one is answered with a
    // challenge, so a spoofed address never gets other players' positions sent to it.
    void handle_menu(const Endpoint& from, const std::vector<std::string>& parts) {
        const std::string key = from.ip + ":" + std::to_string(from.port);
        if (parts[1] == "MENU_LEAVE") {
            menu_.erase(key);
            return;
        }
        std::uint32_t version = 0;
        if (private_only_ || parts.size() < 6 || !is_valid_game_id(parts[2]) || !read_version(parts[3], version) ||
            !valid_public_name(parts[4], 32) || !valid_menu_state(parts[5])) return;
        if (!serves(parts[2])) {
            send_text(transport_, from, "PSYRELAY1|UNSUPPORTED_GAME|" + parts[2]);
            return;
        }
        const auto now = std::chrono::steady_clock::now();
        auto it = menu_.find(key);
        if (it == menu_.end()) {
            if (!allow_listing(from, parts, 6)) return;
            const auto from_ip = std::count_if(menu_.begin(), menu_.end(), [&](const auto& entry) {
                return entry.first.compare(0, from.ip.size() + 1, from.ip + ":") == 0;
            });
            if (menu_.size() >= kMaxMenuPlayers || static_cast<std::size_t>(from_ip) >= kMaxMenuPlayersPerIp) return;
            it = menu_.emplace(key, MenuPlayer{}).first;
            it->second.joined = ++menu_joins_;
            it->second.id = std::to_string(random_());
        }
        MenuPlayer& me = it->second;
        me.game = parts[2];
        me.version = version;
        me.name = sanitize_field(parts[4], 32);
        me.state = content_filter_.contains_blocked(me.name) ? std::string() : parts[5];
        me.last_seen = now;
        if (now - me.last_reply < std::chrono::milliseconds(100)) return;
        me.last_reply = now;

        std::vector<const MenuPlayer*> others;
        for (const auto& [_, p] : menu_) {
            if (&p != &me && !p.state.empty() && p.game == me.game && p.version == me.version) others.push_back(&p);
        }
        // The newest, so the same ones stay until someone new arrives
        std::sort(others.begin(), others.end(), [](const MenuPlayer* a, const MenuPlayer* b) { return a->joined > b->joined; });
        if (others.size() > kMenuPlayersShown) others.resize(kMenuPlayersShown);
        std::string reply = "PSYRELAY1|MENU";
        for (const MenuPlayer* p : others) reply += "|" + p->id + "|" + p->name + "|" + p->state;
        if (now - menu_window_ >= std::chrono::seconds(1)) {
            menu_window_ = now;
            menu_window_bytes_ = 0;
        }
        const std::size_t cost = reply.size() + 28; // with the IPv4 and UDP headers
        if (cost > kMenuBytesPerSec - std::min(menu_window_bytes_, kMenuBytesPerSec)) return;
        menu_window_bytes_ += cost;
        transport_.send_to(from, {reply.begin(), reply.end()});
    }

    // Whether a frame from this player still fits what they may use this second. Nobody can take more
    // than a quarter of the room's share, or much at all before they have joined.
    bool take_player_budget(RelayRoom& room, RelayClientEntry& route, char type, std::size_t bytes) {
        if (type == 'Q') return room.join_requests.take(bytes, kJoinRequestBytesPerSec) || drop();
        const std::size_t limit = route.joined ? std::max(relay_room_bytes_per_sec_ / 4, kMaxRelayPacketBytes * 2)
                                               : kPendingRouteBytesPerSec;
        return (route.sent.take(bytes, limit) || drop()) && take_room_relay_budget(room, bytes);
    }

    bool drop() {
        ++relay_rate_limited_drops_;
        return false;
    }

    static bool valid_menu_state(const std::string& state) {
        return state.size() <= kMaxMenuState && std::all_of(state.begin(), state.end(), [](unsigned char c) {
            return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                   c == ',' || c == '.' || c == '-' || c == '_' || c == ':';
        });
    }

    void evict_stale_rooms() {
        const auto now = std::chrono::steady_clock::now();
        std::erase_if(menu_, [now](const auto& entry) { return now - entry.second.last_seen > std::chrono::seconds(5); });
        for (auto it = rooms_.begin(); it != rooms_.end();) {
            const float age = std::chrono::duration<float>(now - it->second.last_heartbeat).count();
            if (age > room_ttl_sec_) {
                it = rooms_.erase(it);
            } else {
                for (auto route = it->second.routes.begin(); route != it->second.routes.end();) {
                    const auto next = std::next(route);
                    if (now - route->second.last_seen > std::chrono::seconds(30)) close_route(it->second, route);
                    route = next;
                }
                ++it;
            }
        }
    }

    bool check_control_rate_limit(const Endpoint& from) {
        IpRateWindow* w = rate_window(ip_rate_windows_, from.ip, std::chrono::steady_clock::now());
        if (!w || ++w->count > max_control_per_sec_) {
            ++rate_limited_drops_;
            if (w && !w->warned) {
                w->warned = true;
                send_text(transport_, from, "PSYRELAY1|RATE_LIMIT");
            }
            return false;
        }
        return true;
    }

    bool check_relay_rate_limit(const Endpoint& from) {
        IpRateWindow* w = rate_window(relay_rate_windows_, from.ip, std::chrono::steady_clock::now());
        if (!w || ++w->count > max_relay_per_sec_) {
            ++relay_rate_limited_drops_;
            return false;
        }
        return true;
    }

    bool take_room_relay_budget(RelayRoom& room, std::size_t bytes) {
        return (room.relayed.take(bytes, relay_room_bytes_per_sec_) &&
                relayed_total_.take(bytes, relay_total_bytes_per_sec_)) || drop();
    }

    void check_hot_reload() {
        if (banlist_path_.empty() && blocklist_path_.empty()) return;
        const auto now = std::chrono::steady_clock::now();
        if (now - last_reload_check_ < std::chrono::seconds(5)) return;
        last_reload_check_ = now;

        if (!banlist_path_.empty()) {
            std::error_code ec;
            const auto mtime = std::filesystem::last_write_time(banlist_path_, ec);
            if (!ec) {
                if (!banlist_has_mtime_ || mtime != banlist_mtime_) {
                    std::ifstream in(banlist_path_);
                    if (in.is_open()) {
                        std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
                        load_ip_banlist_text(text);
                        banlist_mtime_ = mtime;
                        banlist_has_mtime_ = true;
                        std::cout << "[psynet] Hot-reloaded IP banlist (" << banned_ips_.size()
                                  << " entries) from " << banlist_path_ << "\n";
                        std::cout.flush();
                    }
                }
            } else if (banlist_has_mtime_) {
                banned_ips_.clear();
                banlist_has_mtime_ = false;
                std::cout << "[psynet] IP banlist file removed; cleared active IP bans (0 entries)\n";
                std::cout.flush();
            }
        }

        if (!blocklist_path_.empty()) {
            std::error_code ec;
            const auto mtime = std::filesystem::last_write_time(blocklist_path_, ec);
            if (!ec) {
                if (!blocklist_has_mtime_ || mtime != blocklist_mtime_) {
                    if (content_filter_.load_from_file(blocklist_path_)) {
                        blocklist_mtime_ = mtime;
                        blocklist_has_mtime_ = true;
                        std::cout << "[psynet] Hot-reloaded word blocklist (" << content_filter_.size()
                                  << " entries) from " << blocklist_path_ << "\n";
                        std::cout.flush();
                    }
                }
            }
        }
    }

    UdpTransport transport_;
    std::unordered_map<std::string, MenuPlayer> menu_; // by address and port
    std::uint64_t menu_joins_ = 0;
    std::chrono::steady_clock::time_point menu_window_{};
    std::size_t menu_window_bytes_ = 0;
    std::unordered_map<std::string, RelayRoom> rooms_;
    std::unordered_map<std::string, IpRateWindow> ip_rate_windows_;
    std::unordered_map<std::string, IpRateWindow> relay_rate_windows_;
    std::unordered_map<std::string, IpRateWindow> reply_windows_;
    std::unordered_set<std::string> banned_ips_;
    ContentWordFilter content_filter_;
    std::vector<GameRule> games_{{"psychonauts", 0}};
    std::string banlist_path_;
    std::filesystem::file_time_type banlist_mtime_{};
    bool banlist_has_mtime_ = false;
    std::string blocklist_path_;
    std::filesystem::file_time_type blocklist_mtime_{};
    bool blocklist_has_mtime_ = false;
    std::chrono::steady_clock::time_point last_reload_check_{std::chrono::steady_clock::now()};
    std::string server_label_;
    std::string motd_;
    std::random_device random_;
    std::unordered_map<std::string, ListProof> list_proofs_;
    bool private_only_ = false;
    std::chrono::steady_clock::time_point control_send_window_{};
    std::size_t control_send_bytes_ = 0;
    std::size_t unproven_send_bytes_ = 0;
    std::size_t relay_room_bytes_per_sec_ = kDefaultRelayRoomBytesPerSec;
    std::uint64_t routes_opened_ = 0;
    std::size_t max_rooms_ = kMaxRooms;
    std::chrono::milliseconds route_quiet_{12000}; // games send something every 5 seconds
    std::size_t max_control_per_sec_ = kDefaultControlRatePerSec;
    std::size_t max_relay_per_sec_ = kDefaultRelayRatePerSec;
    float room_ttl_sec_ = 30.0f;
    std::size_t relay_total_bytes_per_sec_ = kDefaultRelayTotalBytesPerSec;
    ByteBudget relayed_total_;
    std::chrono::steady_clock::time_point started_at_{std::chrono::steady_clock::now()};
    std::uint64_t relayed_packets_ = 0;
    std::uint64_t rate_limited_drops_ = 0;
    std::uint64_t relay_rate_limited_drops_ = 0;
    std::uint64_t oversized_drops_ = 0;
};

} // namespace psynet

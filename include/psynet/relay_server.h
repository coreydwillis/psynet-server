#pragma once

// UDP room directory and fallback relay for one or more games.
// docs/protocol.md describes every message. Every room belongs to one game.

#include "psynet/address_limits.h"
#include "psynet/content_filter.h"
#include "psynet/game_registry.h"
#include "psynet/games.h"
#include "psynet/room_signature.h"
#include "psynet/udp_transport.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <charconv>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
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
    bool token_proven = false; // the join request carried a valid LIST_CHALLENGE/PROVE token (#32)
    std::uint64_t opened = 0;
    ByteBudget sent{};
    ByteBudget host_frames{}; // from the host to this player. Counts frames, not bytes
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
    bool is_public = true; // in the list
    bool wants_public = true; // the host asked for it
    bool official = false; // the host proved that it's an official release of its game
    bool has_password = false;
    bool proven = false; // the host showed that it receives what is sent to its address
    std::unordered_map<std::string, RelayClientEntry> routes; // by the player's connection ID
    std::unordered_map<std::string, std::string> host_ids;    // the host's connection ID to the player's
    std::chrono::steady_clock::time_point last_heartbeat{};
    ByteBudget relayed;
    ByteBudget host_frames; // counts frames, not bytes
    ByteBudget host_answers; // the same for answers to joins, apart so a rush of joins can't slow the players
    ByteBudget join_requests; // apart, so a rush of them can't slow the players
    unsigned host_ping_ms = 0; // host to this server, as the host measured it. 0 when it hasn't said
    std::string host_secret;   // per-room 128-bit hex secret returned in REGISTERED (#32)
    bool host_secret_used = false; // once used, updates/close require this secret (survives NAT port changes)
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
    static constexpr std::size_t kMaxReplyBytesPerIp = 16 * 1024; // per second
    static constexpr std::size_t kDefaultRelayRoomBytesPerSec = 2 * 1024 * 1024;
    static constexpr std::size_t kDefaultRelayTotalBytesPerSec = 64 * 1024 * 1024;
    static constexpr std::size_t kMaxListResults = 64;
    static constexpr std::size_t kMaxMenuPlayers = 256;
    static constexpr std::size_t kMaxMenuPlayersPerIp = 4;
    static constexpr std::size_t kMenuPlayersShown = 8;
    static constexpr std::size_t kMaxMenuState = 96;
    static constexpr std::size_t kMenuBytesPerSec = 128 * 1024; // apart from the directory's own budget
    static constexpr std::size_t kDefaultControlRatePerSec = 40;
    static constexpr std::size_t kDefaultRelayRatePerSec = 400;
    static constexpr std::size_t kMaxControlPacketBytes = 512;
    static constexpr std::size_t kMaxRelayPacketBytes = 2048;
    static constexpr std::size_t kDefaultCodeGuessesPerMinute = 20; // per address
    static constexpr std::size_t kMaxPendingPerRoom = 64; // players still joining, beside kMaxRoutesPerRoom who have
    static constexpr std::size_t kPendingRouteBytesPerSec = 16 * 1024;
    static constexpr std::size_t kJoinRequestBytesPerSec = 64 * 1024; // per room

    static constexpr std::size_t kMaxBanlistEntries = 20000;
    static constexpr std::size_t kMaxBannedRanges = 1000; // checked one by one for every message
    static constexpr std::size_t kMaxBanlistFileBytes = 512 * 1024;
    static constexpr std::size_t kMaxClosedRooms = 4096;

    bool start(std::uint16_t port = kDefaultPort) {
        started_at_ = std::chrono::steady_clock::now();
        relayed_packets_ = 0;
        relayed_bytes_ = 0;
        rate_limited_drops_ = 0;
        relay_rate_limited_drops_ = 0;
        room_budget_drops_ = 0;
        oversized_drops_ = 0;
        full_table_drops_ = 0;
        control_counts_.clear();
        relay_counts_.clear();
        reply_counts_.clear();
        code_counts_.clear();
        send_budgets_ = {};
        send_failures_ = 0;
        relayed_total_ = {};
        joins_total_ = {};
        return transport_.bind(port);
    }

    void stop() {
        transport_.close();
        rooms_.clear();
        menu_.clear();
        control_counts_.clear();
        relay_counts_.clear();
        reply_counts_.clear();
    }

    bool wait_readable(int timeout_ms) { return transport_.wait_readable(timeout_ms); }

    std::uint16_t local_port() const { return transport_.local_port(); }
    std::size_t active_room_count() const { return rooms_.size(); }
    std::size_t menu_player_count() const { return menu_.size(); }
    std::uint64_t relayed_packet_count() const { return relayed_packets_; }
    std::uint64_t relayed_byte_count() const { return relayed_bytes_; }
    std::uint64_t rate_limited_drop_count() const { return rate_limited_drops_; }
    std::uint64_t relay_rate_limited_drop_count() const { return relay_rate_limited_drops_; }
    std::uint64_t room_budget_drop_count() const { return room_budget_drops_; }
    std::uint64_t oversized_drop_count() const { return oversized_drops_; }
    std::uint64_t full_table_drop_count() const { return full_table_drops_; }
    std::uint64_t send_failure_count() const { return send_failures_; }

    void set_room_ttl_seconds(float ttl_sec) { room_ttl_sec_ = ttl_sec; }
    void set_route_quiet_time(std::chrono::milliseconds time) { route_quiet_ = time; }
    void set_control_rate_limit(std::size_t max_per_sec) {
        max_control_per_sec_ = std::max<std::size_t>(1, max_per_sec);
    }
    // Different room codes that one address may try or register in a minute.
    void set_code_guess_limit(std::size_t max_per_min) { max_code_guesses_ = std::max<std::size_t>(1, max_per_min); }
    // Overrides the clock used by per-address rate limits (for deterministic tests).
    void set_limit_clock(std::function<SteadyTime()> clock) { limit_clock_ = std::move(clock); }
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
    void set_game_label(const std::string& game, const std::string& label) {
        const std::string clean = sanitize_field(label, 48);
        if (clean.empty()) {
            game_labels_.erase(game);
        } else {
            game_labels_[game] = clean;
        }
    }
    const std::string& game_label(const std::string& game) const {
        const auto it = game_labels_.find(game);
        return (it != game_labels_.end() && !it->second.empty()) ? it->second : server_label_;
    }
    void set_game_motd(const std::string& game, const std::string& motd) {
        const std::string clean = sanitize_field(motd, 120);
        if (clean.empty()) {
            game_motds_.erase(game);
        } else {
            game_motds_[game] = clean;
        }
    }
    const std::string& game_motd(const std::string& game) const {
        const auto it = game_motds_.find(game);
        return (it != game_motds_.end() && !it->second.empty()) ? it->second : motd_;
    }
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
        std::error_code ec_sz;
        const auto fsize = std::filesystem::file_size(path, ec_sz);
        if (!ec) {
            blocklist_mtime_ = mtime;
            blocklist_file_size_ = ec_sz ? 0 : fsize;
            blocklist_has_mtime_ = true;
        } else {
            blocklist_has_mtime_ = false;
        }
        if (content_filter_.load_from_file(path)) {
            evict_blocked_sessions();
            return true;
        }
        blocklist_has_mtime_ = false; // so it's tried again
        return false;
    }
    void set_private_only(bool value) { private_only_ = value; }

    // More public keys, as "mygame:1:<64 hex digits>", beside the ones in the registry. For a game that isn't
    // in it, or a new key before the next server version. The games have to be set first.
    bool set_keys(std::string_view text, std::string& error) {
        std::vector<ReleaseKey> keys = registry_keys();
        for (const std::string& entry : split_words(text)) {
            const auto parts = split_on(entry, ':');
            unsigned number = 0;
            const auto read = parts.size() == 3 ? read_public_key(parts[2]) : std::nullopt;
            if (!read || !read_key_number(parts[1], number)) {
                error = "'" + entry + "' isn't a key (use game:number:64 hex digits)";
                return false;
            }
            if (!serves(parts[0])) {
                error = "'" + parts[0] + "' has a key, but isn't one of the accepted games";
                return false;
            }
            if (std::any_of(keys.begin(), keys.end(), [&](const ReleaseKey& k) { return k.game == parts[0] && k.number == number; })) {
                error = "'" + parts[0] + "' already has a key " + parts[1];
                return false;
            }
            keys.push_back({parts[0], number, *read});
        }
        keys_ = std::move(keys);
        return true;
    }
    // Games whose list only takes rooms from official releases. Other rooms work, but aren't listed.
    // The games and keys have to be set first.
    bool set_official_only(std::string_view text, std::string& error) {
        std::unordered_set<std::string> games;
        for (const std::string& game : split_words(text)) {
            if (!serves(game)) {
                error = "'" + game + "' isn't one of the accepted games";
                return false;
            }
            if (!has_keys(game)) {
                error = "'" + game + "' has no key, so none of its rooms could be listed";
                return false;
            }
            games.insert(game);
        }
        official_only_ = std::move(games);
        return true;
    }
    bool official_only(const std::string& game) const { return official_only_.contains(game); }
    bool has_keys(std::string_view game) const {
        return std::any_of(keys_.begin(), keys_.end(), [&](const ReleaseKey& k) { return k.game == game; });
    }
    std::uint64_t official_room_count() const { return official_rooms_; }
    std::size_t host_secret_room_count() const {
        return static_cast<std::size_t>(std::count_if(
            rooms_.begin(), rooms_.end(), [](const auto& entry) { return entry.second.host_secret_used; }));
    }
    std::size_t join_token_route_count() const {
        std::size_t count = 0;
        for (const auto& [_, room] : rooms_) {
            for (const auto& [__, route] : room.routes) {
                if (route.token_proven) ++count;
            }
        }
        return count;
    }
    void load_blocklist_text(const std::string& text) {
        content_filter_.load_extra_text(text);
        evict_blocked_sessions();
    }
    std::size_t blocklist_size() const { return content_filter_.size(); }

    bool load_ip_banlist_file(const std::string& path) {
        banlist_path_ = path;
        std::error_code ec;
        const auto mtime = std::filesystem::last_write_time(path, ec);
        std::error_code ec_sz;
        const auto fsize = std::filesystem::file_size(path, ec_sz);
        if (!ec) {
            banlist_mtime_ = mtime;
            banlist_file_size_ = ec_sz ? 0 : fsize;
            banlist_has_mtime_ = true;
        } else {
            banlist_has_mtime_ = false;
        }
        std::string text;
        if (!read_bounded_file(path, kMaxBanlistFileBytes, text)) {
            banlist_has_mtime_ = false; // so it's tried again, and reported if it's there
            return false;
        }
        load_ip_banlist_text(text);
        return true;
    }

    // One IPv4 address or range (203.0.113.0/24) per line, with an optional note after #.
    // Lines that are neither, or too many to keep, are skipped and counted, so a mistake shows up in the log.
    void load_ip_banlist_text(const std::string& text) {
        banned_ips_.clear();
        banned_ranges_.clear();
        skipped_bans_ = 0;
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
                if (!add_ban(entry)) ++skipped_bans_;
            }
            if (nl == std::string::npos) break;
            pos = nl + 1;
        }
        evict_banned_sessions();
    }

    void ban_ip(const std::string& ip) {
        const std::size_t first = ip.find_first_not_of(" \t\r\n");
        if (first == std::string::npos) return;
        const std::size_t last = ip.find_last_not_of(" \t\r\n");
        const std::string trimmed = ip.substr(first, last - first + 1);
        if (add_ban(trimmed)) evict_banned_sessions();
    }

    void unban_ip(const std::string& ip) {
        const std::string canonical = UdpTransport::canonicalize_ipv4(ip);
        banned_ips_.erase(canonical.empty() ? ip : canonical);
        IpRange range;
        std::istringstream words(ip);
        std::string entry;
        if (words >> entry && read_ip_range(entry, range)) std::erase(banned_ranges_, range);
    }

    std::size_t banned_ip_count() const { return banned_ips_.size() + banned_ranges_.size(); }
    std::size_t skipped_ban_count() const { return skipped_bans_; }

    bool load_closed_rooms_file(const std::string& path) {
        closed_rooms_path_ = path;
        std::error_code ec;
        const auto mtime = std::filesystem::last_write_time(path, ec);
        std::error_code ec_sz;
        const auto fsize = std::filesystem::file_size(path, ec_sz);
        if (!ec) {
            closed_rooms_mtime_ = mtime;
            closed_rooms_file_size_ = ec_sz ? 0 : fsize;
            closed_rooms_has_mtime_ = true;
        } else {
            closed_rooms_has_mtime_ = false;
        }
        std::string text;
        if (!read_bounded_file(path, kMaxBanlistFileBytes, text)) {
            closed_rooms_has_mtime_ = false;
            return false;
        }
        if (!load_closed_rooms_text(text)) {
            closed_rooms_has_mtime_ = false;
            return false;
        }
        return true;
    }

    // One room code per line, with an optional note after #.
    // Parses into a temporary set so malformed edits don't silently drop active closures.
    // An empty or comment-only file clears closures so `reopen-room` on the last entry takes effect.
    bool load_closed_rooms_text(const std::string& text) {
        std::unordered_set<std::string> parsed;
        std::size_t pos = 0;
        while (pos < text.size() && parsed.size() < kMaxClosedRooms) {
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
                if (!is_valid_room_code(entry)) return false;
                parsed.insert(entry);
            }
            if (nl == std::string::npos) break;
            pos = nl + 1;
        }
        closed_rooms_ = std::move(parsed);
        evict_closed_rooms();
        return true;
    }

    void close_room(const std::string& code) {
        if (!is_valid_room_code(code) || closed_rooms_.size() >= kMaxClosedRooms) return;
        closed_rooms_.insert(code);
        evict_closed_rooms();
    }

    void reopen_room(const std::string& code) {
        closed_rooms_.erase(code);
    }

    bool is_room_closed(std::string_view code) const {
        return closed_rooms_.contains(std::string(code));
    }

    std::size_t closed_room_count() const { return closed_rooms_.size(); }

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
            << "  \"relayed_bytes\": " << relayed_bytes_ << ",\n"
            << "  \"rate_limited_drops\": " << (rate_limited_drops_ + relay_rate_limited_drops_) << ",\n"
            << "  \"room_budget_drops\": " << room_budget_drops_ << ",\n"
            << "  \"banned_ips\": " << banned_ip_count() << ",\n"
            << "  \"host_secret_rooms\": " << host_secret_room_count() << ",\n"
            << "  \"join_token_routes\": " << join_token_route_count() << ",\n"
            << "  \"games\": [";
        for (std::size_t i = 0; i < games_.size(); ++i) {
            const auto [listed, total] = count_rooms(games_[i].id);
            oss << (i ? ", " : "") << "{\"id\": \"" << games_[i].id
                << "\", \"name\": \"" << escape_json(std::string(game_display_name(games_[i].id)))
                << "\", \"public_rooms\": " << listed
                << ", \"total_rooms\": " << total << ", \"max_rooms\": " << room_limit(games_[i].id)
                << ", \"official_only\": " << (official_only(games_[i].id) ? "true" : "false") << "}";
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
                << "\"has_password\": " << (room.has_password ? "true" : "false") << ", "
                << "\"official\": " << (room.official ? "true" : "false")
                << "}";
        }
        if (!first) oss << "\n  ";
        oss << "]\n}\n";
        return oss.str();
    }

    std::string build_prometheus_metrics() const {
        const auto uptime = std::max<long long>(
            0, static_cast<long long>(std::chrono::duration_cast<std::chrono::seconds>(
                                          std::chrono::steady_clock::now() - started_at_)
                                          .count()));
        std::ostringstream oss;
        oss << "# HELP psynet_up Whether the PsyNet directory and relay server is running.\n"
            << "# TYPE psynet_up gauge\n"
            << "psynet_up 1\n"
            << "# HELP psynet_uptime_seconds Server uptime in seconds.\n"
            << "# TYPE psynet_uptime_seconds gauge\n"
            << "psynet_uptime_seconds " << uptime << "\n"
            << "# HELP psynet_rooms_public Current number of public rooms per game.\n"
            << "# TYPE psynet_rooms_public gauge\n"
            << "# HELP psynet_rooms_total Current number of total rooms (public and unlisted) per game.\n"
            << "# TYPE psynet_rooms_total gauge\n"
            << "# HELP psynet_rooms_limit Configured room limit per game.\n"
            << "# TYPE psynet_rooms_limit gauge\n"
            << "# HELP psynet_rooms_official Current number of rooms whose host proved it's an official release, per game.\n"
            << "# TYPE psynet_rooms_official gauge\n"
            << "# HELP psynet_players_in_rooms Reported players in active rooms per game.\n"
            << "# TYPE psynet_players_in_rooms gauge\n"
            << "# HELP psynet_relayed_routes Active client relay routes per game.\n"
            << "# TYPE psynet_relayed_routes gauge\n";
        for (const auto& rule : games_) {
            std::size_t listed = 0;
            std::size_t total = 0;
            std::size_t players = 0;
            std::size_t routes = 0;
            std::size_t official = 0;
            for (const auto& [_, room] : rooms_) {
                if (room.game != rule.id) continue;
                ++total;
                if (room.official) ++official;
                if (room.is_public) ++listed;
                players += room.player_count;
                routes += room.routes.size();
            }
            oss << "psynet_rooms_public{game=\"" << rule.id << "\"} " << listed << "\n"
                << "psynet_rooms_total{game=\"" << rule.id << "\"} " << total << "\n"
                << "psynet_rooms_limit{game=\"" << rule.id << "\"} " << room_limit(rule.id) << "\n"
                << "psynet_rooms_official{game=\"" << rule.id << "\"} " << official << "\n"
                << "psynet_players_in_rooms{game=\"" << rule.id << "\"} " << players << "\n"
                << "psynet_relayed_routes{game=\"" << rule.id << "\"} " << routes << "\n";
        }
        oss << "# HELP psynet_menu_players Current number of players in the menu presence table.\n"
            << "# TYPE psynet_menu_players gauge\n"
            << "psynet_menu_players " << menu_.size() << "\n"
            << "# HELP psynet_relayed_packets_total Total relay frames forwarded.\n"
            << "# TYPE psynet_relayed_packets_total counter\n"
            << "psynet_relayed_packets_total " << relayed_packets_ << "\n"
            << "# HELP psynet_relayed_bytes_total Total relay frame bytes forwarded.\n"
            << "# TYPE psynet_relayed_bytes_total counter\n"
            << "psynet_relayed_bytes_total " << relayed_bytes_ << "\n"
            << "# HELP psynet_drops_total Total dropped packets or rejected requests by reason.\n"
            << "# TYPE psynet_drops_total counter\n"
            << "psynet_drops_total{reason=\"control_rate_limit\"} " << rate_limited_drops_ << "\n"
            << "psynet_drops_total{reason=\"relay_rate_limit\"} " << relay_rate_limited_drops_ << "\n"
            << "psynet_drops_total{reason=\"room_budget\"} " << room_budget_drops_ << "\n"
            << "psynet_drops_total{reason=\"oversized\"} " << oversized_drops_ << "\n"
            << "psynet_drops_total{reason=\"full_table\"} " << full_table_drops_ << "\n"
            << "psynet_drops_total{reason=\"send_failure\"} " << send_failures_ << "\n"
            << "# HELP psynet_banned_ips Number of individual banned IPv4 addresses.\n"
            << "# TYPE psynet_banned_ips gauge\n"
            << "psynet_banned_ips " << banned_ips_.size() << "\n"
            << "# HELP psynet_banned_ranges Number of banned IPv4 CIDR ranges.\n"
            << "# TYPE psynet_banned_ranges gauge\n"
            << "psynet_banned_ranges " << banned_ranges_.size() << "\n"
            << "# HELP psynet_blocklist_entries Number of active content-filter entries.\n"
            << "# TYPE psynet_blocklist_entries gauge\n"
            << "psynet_blocklist_entries " << content_filter_.size() << "\n";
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
            question_bytes_ = dgram.payload.size();
            handle_datagram(dgram);
        }
        evict_stale_rooms();
        return processed;
    }

private:
    struct ReleaseKey {
        std::string game;
        unsigned number = 0;
        PublicKey key{};
    };

    static std::vector<ReleaseKey> registry_keys() {
        std::vector<ReleaseKey> out;
        for (const GameKey& k : kGameKeys) {
            if (const auto key = read_public_key(k.public_key)) out.push_back({std::string(k.game), k.number, *key});
        }
        return out;
    }

    static bool read_key_number(std::string_view text, unsigned& number) {
        const auto result = std::from_chars(text.data(), text.data() + text.size(), number);
        return result.ec == std::errc{} && result.ptr == text.data() + text.size() && number >= 1 && number <= kMaxKeyNumber;
    }

    static std::vector<std::string> split_on(const std::string& text, char separator) {
        std::vector<std::string> out(1);
        for (const char c : text) {
            if (c == separator) out.emplace_back();
            else out.back().push_back(c);
        }
        return out;
    }

    static std::vector<std::string> split_words(std::string_view text) {
        std::vector<std::string> out;
        constexpr std::string_view separators = ", \t\r\n";
        std::size_t pos = 0;
        while ((pos = text.find_first_not_of(separators, pos)) != std::string_view::npos) {
            const std::size_t end = std::min(text.find_first_of(separators, pos), text.size());
            out.emplace_back(text.substr(pos, end - pos));
            pos = end;
        }
        return out;
    }

    bool may_list(const RelayRoom& room) const {
        return room.wants_public && !private_only_ && !is_room_closed(room.room_code) &&
               (room.official || !official_only_.contains(room.game)) &&
               is_valid_level_for_game(room.game, room.host_level) &&
               is_valid_mode_for_game(room.game, room.gamemode);
    }

    static bool constant_time_eq(std::string_view a, std::string_view b) {
        if (a.empty() || a.size() != b.size()) return false;
        unsigned char diff = 0;
        for (std::size_t i = 0; i < a.size(); ++i) {
            diff |= static_cast<unsigned char>(a[i] ^ b[i]);
        }
        return diff == 0;
    }

    std::string make_host_secret() {
        static constexpr char kHex[] = "0123456789abcdef";
        std::string out;
        out.reserve(32);
        try {
            for (int i = 0; i < 4; ++i) {
                const std::uint32_t v = random_();
                for (int shift = 28; shift >= 0; shift -= 4) {
                    out.push_back(kHex[(v >> shift) & 0xFu]);
                }
            }
        } catch (const std::exception&) {
            return {};
        }
        return out;
    }

    static void note_host_secret_used(RelayRoom& room) {
        room.host_secret_used = true;
    }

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

    // What an answer is for. Each kind has its own bytes per second for the whole server, so a rush of
    // one kind can't stop the others.
    enum class Answer : std::size_t {
        Short,     // no larger than the question, so it's no use for flooding someone else
        Challenge, // slightly larger, and needed before anyone can see a room list
        Info,      // larger, for an address that hasn't proved anything
        Proven,    // for an address that answered a challenge
        Count
    };
    struct SendBudget {
        SteadyTime window{};
        std::size_t bytes = 0;
    };

    void send_text(UdpTransport& tx, const Endpoint& to, const std::string& text, Answer kind = Answer::Short) {
        const auto now = std::chrono::steady_clock::now();
        constexpr std::size_t limits[] = {1024 * 1024, 512 * 1024, 64 * 1024, 512 * 1024};
        // Includes the IPv4 and UDP headers.
        const std::size_t cost = text.size() + 28;
        if (kind == Answer::Short && text.size() > question_bytes_) kind = Answer::Info;
        const auto pool = static_cast<std::size_t>(kind);
        SendBudget& budget = send_budgets_[pool];
        if (now - budget.window >= std::chrono::seconds(1)) budget = {now, 0};
        // The container's own health check always gets an answer. Nobody else can receive at this address.
        const bool capped = kind != Answer::Info || to.ip != "127.0.0.1";
        if (capped && cost > limits[pool] - budget.bytes) return;
        auto& use = reply_counts_.at(to.ip, limit_now());
        if (cost + use.amount > kMaxReplyBytesPerIp) return;
        use.amount += static_cast<std::uint32_t>(cost);
        if (capped) budget.bytes += cost;
        if (!tx.send_to(to, {text.begin(), text.end()})) ++send_failures_;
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

    // 16 bytes that nobody outside can predict, without asking the system for more randomness.
    std::string random_id() {
        std::string id;
        const std::string count = std::to_string(++ids_made_);
        for (const char half : {'a', 'b'}) {
            const std::uint64_t part = id_key_(count + half);
            for (int shift = 0; shift < 64; shift += 8) id.push_back(static_cast<char>(part >> shift & 0xff));
        }
        return id;
    }

    // Whether there's a place for one more room of this game. Hosts that haven't proved their address
    // can hold three quarters of the places, and give theirs up when they go quiet or when a proven
    // host needs one. So rooms that nobody really hosts can't keep players from hosting.
    bool make_place(const std::string& game, bool proven) {
        const auto now = std::chrono::steady_clock::now();
        const auto places = [&](std::size_t limit) {
            return proven ? limit : std::max<std::size_t>(1, limit - limit / 4);
        };
        const auto full = [&](std::string_view of, std::size_t limit) {
            std::size_t all = 0, unproven = 0;
            for (const auto& [_, room] : rooms_) {
                if (!of.empty() && room.game != of) continue;
                ++all;
                if (!room.proven) ++unproven;
            }
            return all >= limit || (!proven && unproven >= places(limit));
        };
        const auto free_one = [&](std::string_view of) {
            auto quietest = rooms_.end();
            for (auto it = rooms_.begin(); it != rooms_.end(); ++it) {
                if (it->second.proven || (!of.empty() && it->second.game != of)) continue;
                if (quietest == rooms_.end() || it->second.last_heartbeat < quietest->second.last_heartbeat) quietest = it;
            }
            // Hosts register every 5 seconds, so one that is quiet for 12 has missed two.
            if (quietest == rooms_.end() ||
                (!proven && now - quietest->second.last_heartbeat <= std::chrono::seconds(12))) return false;
            rooms_.erase(quietest);
            return true;
        };
        if (full(game, room_limit(game)) && !free_one(game)) return false;
        return !full({}, max_rooms_) || free_one({});
    }

    // Counts another room code that this address tried or registered. Repeating the last one is free,
    // so waiting for a friend's room costs nothing.
    bool count_code(const Endpoint& from, const std::string& code) {
        auto& use = code_counts_.at(from.ip, limit_now());
        const auto id = static_cast<std::uint32_t>(id_key_(code)) | 1u;
        if (use.last != id) {
            use.last = id;
            ++use.amount;
        }
        return use.amount <= max_code_guesses_;
    }

    static bool read_player_count(std::string_view input, unsigned& value) {
        const auto result = std::from_chars(input.data(), input.data() + input.size(), value);
        return result.ec == std::errc{} && result.ptr == input.data() + input.size() && value <= 16;
    }

    struct IpRange {
        std::uint32_t network = 0;
        std::uint32_t mask = 0;
        bool operator==(const IpRange&) const = default;
    };

    static bool read_ipv4(std::string_view text, std::uint32_t& out) {
        out = 0;
        for (int part = 0; part < 4; ++part) {
            unsigned value = 256;
            const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
            if (result.ec != std::errc{} || value > 255 || result.ptr - text.data() > 3) return false;
            if (text[0] == '0' && result.ptr - text.data() > 1) return false; // some programs read 010 as 8
            out = out << 8 | value;
            text.remove_prefix(static_cast<std::size_t>(result.ptr - text.data()));
            if (part == 3) return text.empty();
            if (text.empty() || text[0] != '.') return false;
            text.remove_prefix(1);
        }
        return false;
    }

    static bool read_ip_range(std::string_view text, IpRange& out) {
        const std::size_t slash = text.find('/');
        if (slash == std::string_view::npos || !read_ipv4(text.substr(0, slash), out.network)) return false;
        const std::string_view length = text.substr(slash + 1);
        unsigned bits = 0;
        const auto result = std::from_chars(length.data(), length.data() + length.size(), bits);
        // Shorter than /8 is more likely a slip than a ban.
        if (result.ec != std::errc{} || result.ptr != length.data() + length.size() || bits < 8 || bits > 32) return false;
        out.mask = ~std::uint32_t{0} << (32 - bits);
        out.network &= out.mask;
        return true;
    }

    bool add_ban(const std::string& entry) {
        if (const std::string ip = UdpTransport::canonicalize_ipv4(entry); !ip.empty()) {
            if (banned_ips_.size() >= kMaxBanlistEntries) return banned_ips_.count(ip) > 0;
            banned_ips_.insert(ip);
            return true;
        }
        IpRange range;
        if (!read_ip_range(entry, range)) return false;
        if (std::find(banned_ranges_.begin(), banned_ranges_.end(), range) != banned_ranges_.end()) return true;
        if (banned_ranges_.size() >= kMaxBannedRanges) return false;
        banned_ranges_.push_back(range);
        return true;
    }

    bool is_banned(const std::string& ip) const {
        if (banned_ips_.count(ip)) return true;
        std::uint32_t value = 0;
        return !banned_ranges_.empty() && read_ipv4(ip, value) &&
               std::any_of(banned_ranges_.begin(), banned_ranges_.end(),
                           [value](const IpRange& r) { return (value & r.mask) == r.network; });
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
        const std::size_t base_q_len = 22u + p[5];
        if (request && !check_control_rate_limit(d.from)) return;
        bool token_proven = false;
        if (request && p.size() > base_q_len) {
            if (p.size() - base_q_len > 64) return;
            const std::string token(p.begin() + base_q_len, p.end());
            const auto now_check = std::chrono::steady_clock::now();
            if (!proof_.check(token, d.from.ip, d.from.port, now_check)) {
                send_text(transport_, d.from, "PSYRELAY1|LIST_CHALLENGE|" + proof_.token(d.from.ip, d.from.port, now_check),
                          Answer::Challenge);
                return;
            }
            token_proven = true;
        }
        std::string code(p.begin()+6, p.begin()+6+p[5]);
        if (!is_valid_room_code(code)) return;
        auto it = rooms_.find(code);
        if (it == rooms_.end()) {
            if (request) {
                if (!token_proven) {
                    send_text(transport_, d.from,
                              "PSYRELAY1|LIST_CHALLENGE|" + proof_.token(d.from.ip, d.from.port, std::chrono::steady_clock::now()),
                              Answer::Challenge);
                    return;
                }
                send_text(transport_, d.from, count_code(d.from, code) ? "PSYRELAY1|NOTFOUND|" + code
                                                                       : "PSYRELAY1|RATE_LIMIT");
            } else {
                check_relay_rate_limit(d.from);
            }
            return;
        }
        auto& room = it->second;
        const bool from_host = d.from == room.host_endpoint;
        if (from_host) {
            if (request) return;
            // A host sends to every player, so each of its rooms gets the shares of its joined players together.
            const bool fits = p[4] == 'K' ? room.host_answers.take(1, max_relay_per_sec_)
                                          : room.host_frames.take(1, max_relay_per_sec_ * std::max<std::size_t>(1, joined_count(room)));
            if (!fits) {
                ++relay_rate_limited_drops_; // too many frames, not too many bytes
                return;
            }
        } else if (!request && !check_relay_rate_limit(d.from)) {
            return;
        }
        const auto id_at = p.begin() + 6 + p[5];
        const std::string id(id_at, id_at + 16);
        auto& routes = room.routes;
        auto now = std::chrono::steady_clock::now();
        // The host sees this server's own random ID for each player. When it uses that ID, it really
        // is at its address. The ID means nothing to the games, and each side only ever sees one.
        const auto forward = [&](const Endpoint& to, const std::string& as) {
            std::vector<std::uint8_t> frame =
                request ? std::vector<std::uint8_t>(p.begin(), p.begin() + base_q_len) : p;
            std::copy(as.begin(), as.end(), frame.begin() + 6 + p[5]);
            return transport_.send_to(to, frame);
        };
        bool sent = false;
        if (from_host) {
            if (p[4] != 'K' && p[4] != 'D') return;
            const auto known = room.host_ids.find(id);
            if (known == room.host_ids.end()) return;
            const auto route = routes.find(known->second);
            if (route == routes.end()) return;
            // One player never gets more than one player's share, however many are in the room.
            if (p[4] == 'D' && !route->second.host_frames.take(1, max_relay_per_sec_)) {
                ++relay_rate_limited_drops_; // too many frames, not too many bytes
                return;
            }
            if (!take_room_relay_budget(room, p.size())) return;
            route->second.answered = true;
            room.proven = true;
            if (p[4] == 'D' && route->second.talking && !route->second.joined && joined_count(room) < kMaxRoutesPerRoom)
                route->second.joined = true;
            sent = forward(route->second.endpoint, route->first);
        } else {
            if (request && !routes.count(id)) {
                if (!token_proven) {
                    send_text(transport_, d.from, "PSYRELAY1|LIST_CHALLENGE|" + proof_.token(d.from.ip, d.from.port, now),
                              Answer::Challenge);
                    return;
                }
                // Counted like a missing room, so the answers don't differ.
                if (!room.is_public && !count_code(d.from, code)) {
                    send_text(transport_, d.from, "PSYRELAY1|RATE_LIMIT");
                    return;
                }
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
                    ++full_table_drops_;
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
                entry.token_proven = token_proven;
                room.host_ids[entry.host_id] = id;
                routes.emplace(id, std::move(entry));
            }
            auto route = routes.find(id);
            if (route == routes.end() || !(route->second.endpoint == d.from)) return;
            if (request && token_proven) route->second.token_proven = true;
            if (!request && p[4] != 'R' && p[4] != 'D') return;
            // A real host answers a join first. Until it does, nothing else is sent to its address.
            if (!request && !route->second.answered) return;
            route->second.last_seen = now; // still here, even when the room is over its budget
            if (!request) route->second.talking = true;
            if (!take_player_budget(room, route->second, static_cast<char>(p[4]), p.size())) return;
            sent = forward(room.host_endpoint, route->second.host_id);
        }
        if (sent) {
            ++relayed_packets_;
            relayed_bytes_ += request ? base_q_len : p.size();
        } else {
            ++send_failures_;
        }
    }

    // `fields` counts the command's own fields; the challenge token follows them.
    bool allow_listing(const Endpoint& from, const std::vector<std::string>& parts,
                       std::size_t fields) {
        const auto now = std::chrono::steady_clock::now();
        if (parts.size() == fields + 1) return proof_.check(parts[fields], from.ip, from.port, now);
        if (parts.size() == fields) {
            send_text(transport_, from, "PSYRELAY1|LIST_CHALLENGE|" + proof_.token(from.ip, from.port, now),
                      Answer::Challenge);
        }
        return false;
    }

    void handle_datagram(const ReceivedDatagram& dgram) {
        if (is_banned(dgram.from.ip)) {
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

            auto existing = rooms_.find(code);
            // A host can add an address proof (field 14) and/or host secret (field 14 on refresh, or field 15).
            const bool proven = (parts.size() == 14 || parts.size() == 15) && !parts[13].empty() &&
                                proof_.check(parts[13], dgram.from.ip, dgram.from.port,
                                             std::chrono::steady_clock::now());
            const bool has_secret_14 = existing != rooms_.end() && parts.size() == 14 &&
                                       constant_time_eq(parts[13], existing->second.host_secret);
            const bool has_secret_15 = existing != rooms_.end() && parts.size() == 15 &&
                                       (parts[13].empty() || proven) &&
                                       constant_time_eq(parts[14], existing->second.host_secret);
            const bool secret_ok = has_secret_14 || has_secret_15;
            const bool bad_secret_for_locked_room =
                existing != rooms_.end() && existing->second.host_secret_used &&
                (parts.size() == 13 || (parts.size() == 14 && !has_secret_14) ||
                 (parts.size() == 15 && !has_secret_15));
            const bool bad_extra =
                parts.size() != 13 && !proven && !secret_ok && !bad_secret_for_locked_room;
            if (parts.size() < 13 || bad_extra || !valid_public_name(parts[7], 32) ||
                !valid_public_name(parts[10], 48) || (parts[8] != "0" && parts[8] != "1") ||
                (parts[9] != "0" && parts[9] != "1")) {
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
            if (is_room_closed(code)) {
                send_text(transport_, dgram.from, "PSYRELAY1|ROOM_CLOSED|" + code);
                return;
            }
            if (const KnownGame* known = find_known_game(game); known && version < known->min_protocol_version) {
                send_text(transport_, dgram.from,
                          "PSYRELAY1|UPDATE_REQUIRED|" + game + "|" + std::to_string(known->min_protocol_version));
                return;
            }
            const std::string host_name = sanitize_field(parts[7], 32);
            const std::string server_name = sanitize_field(parts[10], 48);

            if (content_filter_.contains_blocked(code) ||
                content_filter_.contains_blocked(parts[5]) || // the mode and level are shown to players too
                content_filter_.contains_blocked(parts[6]) ||
                content_filter_.contains_blocked(host_name) ||
                content_filter_.contains_blocked(server_name)) {
                send_text(transport_, dgram.from, "PSYRELAY1|BLOCKED_NAME|" + code);
                return;
            }

            std::string new_secret;
            if (existing != rooms_.end()) {
                // Never move a room to another game. Once the host uses its secret, only that secret may refresh it
                // (even if the host's NAT port changed). Before then, keep matching source endpoint for older clients.
                const bool allowed = existing->second.game == game &&
                                     (existing->second.host_secret_used
                                          ? secret_ok
                                          : (secret_ok || existing->second.host_endpoint == dgram.from));
                if (!allowed) {
                    send_text(transport_, dgram.from, count_code(dgram.from, code) ? "PSYRELAY1|TAKEN|" + code
                                                                                  : "PSYRELAY1|RATE_LIMIT");
                    return;
                }
            } else {
                if (!count_code(dgram.from, code)) {
                    send_text(transport_, dgram.from, "PSYRELAY1|RATE_LIMIT");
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
                new_secret = make_host_secret();
                if (new_secret.empty()) return;
                if (!make_place(game, proven)) {
                    ++full_table_drops_;
                    send_text(transport_, dgram.from, "PSYRELAY1|FULL");
                    return;
                }
            }

            RelayRoom& room = rooms_[code];
            if (room.host_secret.empty()) {
                room.host_secret = std::move(new_secret);
            }
            if (secret_ok) {
                note_host_secret_used(room);
            }
            room.proven = room.proven || proven;
            room.game = game;
            room.version = version;
            room.room_code = code;
            room.host_endpoint = dgram.from;
            room.player_count = static_cast<std::uint8_t>(players);
            room.max_players = static_cast<std::uint8_t>(max_players);
            room.gamemode = sanitize_field(parts[5], 24);
            room.host_level = sanitize_field(parts[6], 16);
            room.host_name = host_name.empty() ? "Host" : host_name;
            room.wants_public = parts[8] == "1";
            room.is_public = may_list(room);
            room.has_password = parts[9] == "1";
            room.server_name = server_name.empty() ? (room.host_name + "'s Lobby") : server_name;
            room.last_heartbeat = std::chrono::steady_clock::now();

            send_text(transport_, dgram.from,
                      "PSYRELAY1|REGISTERED|" + code + "|" + dgram.from.ip + "|" +
                          std::to_string(dgram.from.port) + "|" + room.host_secret);
            // Asked again each time the host registers, so it also proves itself after a restart of this server,
            // and when another player has taken over the room. Older games ignore it.
            if (room.wants_public && !private_only_ && !room.official && has_keys(game)) {
                send_text(transport_, dgram.from,
                          "PSYRELAY1|SIGN_ROOM|" + code + "|" +
                              proof_.token(dgram.from.ip, dgram.from.port, std::chrono::steady_clock::now()) + "|" +
                              (official_only(game) ? "1" : "0"),
                          Answer::Challenge);
            }
            return;
        }

        // SIGNATURE|code|key number|token|signature
        if (cmd == "SIGNATURE" && parts.size() == 6) {
            const auto it = rooms_.find(parts[2]);
            if (it == rooms_.end() || !(it->second.host_endpoint == dgram.from)) return;
            RelayRoom& room = it->second;
            unsigned number = 0;
            // The token first, because it's quick: nobody can make this server check signatures from a made-up address.
            const bool good = room.official ||
                (read_key_number(parts[3], number) &&
                 proof_.check(parts[4], dgram.from.ip, dgram.from.port, std::chrono::steady_clock::now()) &&
                 std::any_of(keys_.begin(), keys_.end(), [&](const ReleaseKey& k) {
                     return k.game == room.game && k.number == number &&
                            check_room_signature(k.key, room.game, number, room.room_code, parts[4], parts[5]);
                 }));
            if (good && !room.official) {
                room.official = room.proven = true;
                room.is_public = may_list(room);
                ++official_rooms_;
                std::cout << "[psynet] A " << room.game << " room is from an official release (key " << number << ")" << std::endl;
            }
            send_text(transport_, dgram.from, (good ? "PSYRELAY1|SIGNED|" : "PSYRELAY1|BAD_SIGNATURE|") + room.room_code);
            return;
        }

        // Asks for the proof that a host can add to REGISTER3.
        if (cmd == "PROVE" && parts.size() == 2) {
            allow_listing(dgram.from, parts, 2);
            return;
        }

        if (cmd == "UNREGISTER" && parts.size() >= 3) {
            if (!is_valid_room_code(parts[2])) return;
            auto it = rooms_.find(parts[2]);
            if (it == rooms_.end()) return;
            const bool secret_ok = parts.size() >= 4 && constant_time_eq(parts[3], it->second.host_secret);
            if (secret_ok) note_host_secret_used(it->second);
            const bool allowed = it->second.host_secret_used
                                     ? secret_ok
                                     : (secret_ok || it->second.host_endpoint == dgram.from);
            if (allowed) {
                rooms_.erase(it);
            }
            return;
        }

        // How far the host is from this server, so a list can add the browser's own distance. A separate
        // command, because older servers refuse a REGISTER3 with another field.
        if (cmd == "HOST_PING" && (parts.size() == 4 || parts.size() == 5)) {
            unsigned ms = 0;
            const auto result = std::from_chars(parts[3].data(), parts[3].data() + parts[3].size(), ms);
            const auto it = rooms_.find(parts[2]);
            if (result.ec == std::errc{} && result.ptr == parts[3].data() + parts[3].size() && ms >= 1 && ms <= 5000 &&
                it != rooms_.end()) {
                const bool secret_ok = parts.size() == 5 && constant_time_eq(parts[4], it->second.host_secret);
                if (secret_ok) {
                    note_host_secret_used(it->second);
                    it->second.host_endpoint = dgram.from;
                }
                const bool allowed = it->second.host_secret_used
                                         ? secret_ok
                                         : (secret_ok || it->second.host_endpoint == dgram.from);
                if (allowed) {
                    it->second.host_ping_ms = ms;
                }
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
            const std::string& label = game_label(game);
            const std::string& motd = game_motd(game);
            std::string pong = "PSYRELAY1|PONG|" + std::to_string(listed) + "|" + std::to_string(total);
            if (!label.empty() || !motd.empty()) {
                pong += "|" + label;
            }
            if (!motd.empty()) {
                pong += "|" + motd;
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
            send_text(transport_, dgram.from, reply, Answer::Proven);
            return;
        }

        if (cmd == "LOOKUP3") {
            if (parts.size() < 4 || !is_valid_game_id(parts[2]) || !is_valid_room_code(parts[3])) return;
            const std::string& game = parts[2];
            const std::string& code = parts[3];
            if (!serves(game)) {
                send_text(transport_, dgram.from, "PSYRELAY1|UNSUPPORTED_GAME|" + game);
                return;
            }
            if (!allow_listing(dgram.from, parts, 4)) return;
            const auto it = rooms_.find(code);
            if (it == rooms_.end()) {
                send_text(transport_, dgram.from,
                          count_code(dgram.from, code) ? "PSYRELAY1|NOTFOUND|" + code : "PSYRELAY1|RATE_LIMIT",
                          Answer::Proven);
                return;
            }
            const RelayRoom& room = it->second;
            if (!room.is_public && !count_code(dgram.from, code)) {
                send_text(transport_, dgram.from, "PSYRELAY1|RATE_LIMIT", Answer::Proven);
                return;
            }
            std::ostringstream oss;
            oss << "PSYRELAY1|ROOM|" << room.room_code << "|" << room.game << "|" << room.version << "|"
                << static_cast<unsigned>(room.player_count) << "|" << static_cast<unsigned>(room.max_players) << "|"
                << (room.has_password ? "1" : "0") << "|" << room.gamemode << "|" << room.host_level << "|"
                << room.host_name << "|" << room.server_name;
            if (room.host_ping_ms) oss << "|" << room.host_ping_ms;
            send_text(transport_, dgram.from, oss.str(), Answer::Proven);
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
            std::vector<const RelayRoom*> listed;
            listed.reserve(rooms_.size());
            for (const auto& [_, room] : rooms_) {
                if (room.is_public && room.game == game) listed.push_back(&room);
            }
            std::sort(listed.begin(), listed.end(), [](const RelayRoom* a, const RelayRoom* b) {
                return a->last_heartbeat > b->last_heartbeat;
            });
            if (listed.size() > kMaxListResults) listed.resize(kMaxListResults);
            for (const RelayRoom* room : listed) {
                std::ostringstream oss;
                // The host's address is never shown
                oss << "PSYRELAY1|LOBBY|" << room->room_code << "|0.0.0.0|27777|"
                    << static_cast<unsigned>(room->player_count) << "|"
                    << static_cast<unsigned>(room->max_players) << "|"
                    << room->gamemode << "|" << room->host_level << "|" << room->host_name << "|"
                    << (room->has_password ? "1" : "0") << "|" << room->server_name << "|" << room->version;
                if (room->host_ping_ms) oss << "|" << room->host_ping_ms;
                send_text(transport_, dgram.from, oss.str(), Answer::Proven);
            }
            send_text(transport_, dgram.from, "PSYRELAY1|LIST_END|" + std::to_string(listed.size()), Answer::Proven);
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
        if (const KnownGame* known = find_known_game(parts[2]); known && version < known->min_protocol_version) {
            send_text(transport_, from,
                      "PSYRELAY1|UPDATE_REQUIRED|" + parts[2] + "|" + std::to_string(known->min_protocol_version));
            return;
        }
        const auto now = std::chrono::steady_clock::now();
        auto it = menu_.find(key);
        if (it == menu_.end()) {
            if (!allow_listing(from, parts, 6)) return;
            const auto from_ip = std::count_if(menu_.begin(), menu_.end(), [&](const auto& entry) {
                return entry.first.compare(0, from.ip.size() + 1, from.ip + ":") == 0;
            });
            if (menu_.size() >= kMaxMenuPlayers || static_cast<std::size_t>(from_ip) >= kMaxMenuPlayersPerIp) {
                ++full_table_drops_;
                return;
            }
            std::string generated_id;
            try {
                generated_id = std::to_string(random_());
            } catch (const std::exception&) {
                return;
            }
            it = menu_.emplace(key, MenuPlayer{}).first;
            it->second.joined = ++menu_joins_;
            it->second.id = std::move(generated_id);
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
        auto& use = reply_counts_.at(from.ip, limit_now());
        if (cost + use.amount > kMaxReplyBytesPerIp) return;
        use.amount += static_cast<std::uint32_t>(cost);
        menu_window_bytes_ += cost;
        if (!transport_.send_to(from, {reply.begin(), reply.end()})) {
            ++send_failures_;
        }
    }

    // Whether a frame from this player still fits what they may use this second. Nobody can take more
    // than a quarter of the room's share, or much at all before they have joined.
    bool take_player_budget(RelayRoom& room, RelayClientEntry& route, char type, std::size_t bytes) {
        if (type == 'Q') {
            // An eighth of the server's total is for these, so they can't use up what players need.
            return (room.join_requests.take(bytes, kJoinRequestBytesPerSec) &&
                    joins_total_.take(bytes, relay_total_bytes_per_sec_ / 8)) || drop();
        }
        // Always enough for one full frame, however low the room's limit is
        const std::size_t limit = route.joined ? std::max(relay_room_bytes_per_sec_ / 4, kMaxRelayPacketBytes + 128)
                                               : kPendingRouteBytesPerSec;
        return (route.sent.take(bytes, limit) || drop()) && take_room_relay_budget(room, bytes);
    }

    bool drop() {
        ++room_budget_drops_;
        return false;
    }

    static bool valid_menu_state(const std::string& state) {
        return state.size() <= kMaxMenuState && std::all_of(state.begin(), state.end(), [](unsigned char c) {
            return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                   c == ',' || c == '.' || c == '-' || c == '_' || c == ':';
        });
    }

    static bool read_bounded_file(const std::string& path, std::size_t max_bytes, std::string& out) {
        std::ifstream in(path, std::ios::binary);
        if (!in.is_open()) return false;
        std::string text(max_bytes + 1, '\0');
        in.read(text.data(), static_cast<std::streamsize>(text.size()));
        if (in.bad() || in.gcount() == static_cast<std::streamsize>(text.size())) return false;
        text.resize(static_cast<std::size_t>(in.gcount()));
        out = std::move(text);
        return true;
    }

    void evict_banned_sessions() {
        if (banned_ip_count() == 0) return;
        for (auto it = rooms_.begin(); it != rooms_.end();) {
            if (is_banned(it->second.host_endpoint.ip)) {
                it = rooms_.erase(it);
            } else {
                for (auto route = it->second.routes.begin(); route != it->second.routes.end();) {
                    const auto next = std::next(route);
                    if (is_banned(route->second.endpoint.ip)) close_route(it->second, route);
                    route = next;
                }
                ++it;
            }
        }
        std::erase_if(menu_, [this](const auto& entry) {
            const std::size_t colon = entry.first.rfind(':');
            const std::string ip = (colon == std::string::npos) ? entry.first : entry.first.substr(0, colon);
            return is_banned(ip);
        });
    }

    void evict_blocked_sessions() {
        if (content_filter_.empty()) return;
        std::erase_if(rooms_, [this](const auto& entry) {
            const auto& r = entry.second;
            return content_filter_.contains_blocked(r.room_code) ||
                   content_filter_.contains_blocked(r.gamemode) ||
                   content_filter_.contains_blocked(r.host_level) ||
                   content_filter_.contains_blocked(r.host_name) ||
                   content_filter_.contains_blocked(r.server_name);
        });
        for (auto& [_, p] : menu_) {
            if (!p.state.empty() && content_filter_.contains_blocked(p.name)) {
                p.state.clear();
            }
        }
    }

    void evict_closed_rooms() {
        if (closed_rooms_.empty()) return;
        std::erase_if(rooms_, [this](const auto& entry) {
            return closed_rooms_.contains(entry.second.room_code);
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
        auto& use = control_counts_.at(from.ip, limit_now());
        if (++use.amount <= max_control_per_sec_) return true;
        ++rate_limited_drops_;
        if (!use.warned) {
            use.warned = true;
            send_text(transport_, from, "PSYRELAY1|RATE_LIMIT");
        }
        return false;
    }

    bool check_relay_rate_limit(const Endpoint& from) {
        if (++relay_counts_.at(from.ip, limit_now()).amount <= max_relay_per_sec_) return true;
        ++relay_rate_limited_drops_;
        return false;
    }

    bool take_room_relay_budget(RelayRoom& room, std::size_t bytes) {
        return (room.relayed.take(bytes, relay_room_bytes_per_sec_) &&
                relayed_total_.take(bytes, relay_total_bytes_per_sec_ - relay_total_bytes_per_sec_ / 8)) || drop();
    }

    void check_hot_reload() {
        if (banlist_path_.empty() && blocklist_path_.empty() && closed_rooms_path_.empty()) return;
        const auto now = std::chrono::steady_clock::now();
        if (now - last_reload_check_ < std::chrono::seconds(5)) return;
        last_reload_check_ = now;

        if (!banlist_path_.empty()) {
            std::error_code ec;
            const auto mtime = std::filesystem::last_write_time(banlist_path_, ec);
            if (!ec) {
                std::error_code ec_sz;
                const auto fsize = std::filesystem::file_size(banlist_path_, ec_sz);
                const std::uintmax_t sz = ec_sz ? 0 : fsize;
                if (!banlist_has_mtime_ || mtime != banlist_mtime_ || sz != banlist_file_size_) {
                    std::string text;
                    if (!read_bounded_file(banlist_path_, kMaxBanlistFileBytes, text)) {
                        if (!banlist_unreadable_) {
                            std::cout << "[psynet] Can't use " << banlist_path_
                                      << ". It's larger than 512 KiB, or the server isn't allowed to read it (try chmod 644)" << std::endl;
                        }
                        banlist_unreadable_ = true;
                    } else {
                        banlist_unreadable_ = false;
                        load_ip_banlist_text(text);
                        banlist_mtime_ = mtime;
                        banlist_file_size_ = sz;
                        banlist_has_mtime_ = true;
                        std::cout << "[psynet] Hot-reloaded IP banlist (" << banned_ip_count()
                                  << " entries) from " << banlist_path_ << "\n";
                        if (skipped_bans_) {
                            std::cout << "[psynet] Skipped " << skipped_bans_
                                      << " ban lines. They aren't an IPv4 address or range, or the list is full\n";
                        }
                        std::cout.flush();
                    }
                }
            } else if (banlist_has_mtime_ && ec == std::errc::no_such_file_or_directory) {
                banned_ips_.clear();
                banned_ranges_.clear();
                banlist_file_size_ = 0;
                banlist_has_mtime_ = false;
                std::cout << "[psynet] IP banlist file removed; cleared active IP bans (0 entries)\n";
                std::cout.flush();
            }
        }

        if (!blocklist_path_.empty()) {
            std::error_code ec;
            const auto mtime = std::filesystem::last_write_time(blocklist_path_, ec);
            if (!ec) {
                std::error_code ec_sz;
                const auto fsize = std::filesystem::file_size(blocklist_path_, ec_sz);
                const std::uintmax_t sz = ec_sz ? 0 : fsize;
                if (!blocklist_has_mtime_ || mtime != blocklist_mtime_ || sz != blocklist_file_size_) {
                    if (content_filter_.load_from_file(blocklist_path_)) {
                        blocklist_mtime_ = mtime;
                        blocklist_file_size_ = sz;
                        blocklist_has_mtime_ = true;
                        blocklist_unreadable_ = false;
                        evict_blocked_sessions();
                        std::cout << "[psynet] Hot-reloaded word blocklist (" << content_filter_.size()
                                  << " entries) from " << blocklist_path_ << "\n";
                        std::cout.flush();
                    } else if (!blocklist_unreadable_) {
                        blocklist_unreadable_ = true;
                        std::cerr << "[psynet] Could not reload word blocklist from " << blocklist_path_
                                  << " (unreadable or over 512 KiB); keeping current list\n";
                    }
                }
            } else if (blocklist_has_mtime_ && ec == std::errc::no_such_file_or_directory) {
                content_filter_.reset_to_bundled();
                blocklist_file_size_ = 0;
                blocklist_has_mtime_ = false;
                blocklist_unreadable_ = false;
                std::cout << "[psynet] Word blocklist file removed; reverted to bundled list ("
                          << content_filter_.size() << " entries)\n";
                std::cout.flush();
            }
        }

        if (!closed_rooms_path_.empty()) {
            std::error_code ec;
            const auto mtime = std::filesystem::last_write_time(closed_rooms_path_, ec);
            if (!ec) {
                std::error_code ec_sz;
                const auto fsize = std::filesystem::file_size(closed_rooms_path_, ec_sz);
                const std::uintmax_t sz = ec_sz ? 0 : fsize;
                if (!closed_rooms_has_mtime_ || mtime != closed_rooms_mtime_ || sz != closed_rooms_file_size_) {
                    std::string text;
                    if (!read_bounded_file(closed_rooms_path_, kMaxBanlistFileBytes, text)) {
                        if (!closed_rooms_unreadable_) {
                            std::cout << "[psynet] Can't use " << closed_rooms_path_
                                      << ". It's larger than 512 KiB, or the server isn't allowed to read it (try chmod 644)" << std::endl;
                        }
                        closed_rooms_unreadable_ = true;
                    } else if (!load_closed_rooms_text(text)) {
                        if (!closed_rooms_unreadable_) {
                            std::cout << "[psynet] Ignored " << closed_rooms_path_
                                      << " (no valid room codes found); keeping current closed rooms\n";
                            std::cout.flush();
                        }
                        closed_rooms_unreadable_ = true;
                        closed_rooms_mtime_ = mtime;
                        closed_rooms_file_size_ = sz;
                        closed_rooms_has_mtime_ = true;
                    } else {
                        closed_rooms_unreadable_ = false;
                        closed_rooms_mtime_ = mtime;
                        closed_rooms_file_size_ = sz;
                        closed_rooms_has_mtime_ = true;
                        std::cout << "[psynet] Hot-reloaded closed rooms (" << closed_rooms_.size()
                                  << " entries) from " << closed_rooms_path_ << "\n";
                        std::cout.flush();
                    }
                }
            } else if (closed_rooms_has_mtime_ && ec == std::errc::no_such_file_or_directory) {
                closed_rooms_.clear();
                closed_rooms_file_size_ = 0;
                closed_rooms_has_mtime_ = false;
                closed_rooms_unreadable_ = false;
                std::cout << "[psynet] Closed rooms file removed; cleared closed rooms (0 entries)\n";
                std::cout.flush();
            }
        }
    }

    SteadyTime limit_now() const {
        return limit_clock_ ? limit_clock_() : std::chrono::steady_clock::now();
    }

    UdpTransport transport_;
    std::function<SteadyTime()> limit_clock_;
    std::unordered_map<std::string, MenuPlayer> menu_; // by address and port
    std::uint64_t menu_joins_ = 0;
    std::chrono::steady_clock::time_point menu_window_{};
    std::size_t menu_window_bytes_ = 0;
    std::unordered_map<std::string, RelayRoom> rooms_;
    AddressCounts control_counts_; // messages
    AddressCounts relay_counts_;   // frames
    AddressCounts reply_counts_;   // bytes
    AddressCounts code_counts_{std::chrono::seconds(60), true}; // different room codes
    AddressProof proof_;
    KeyedHash id_key_;
    std::uint64_t ids_made_ = 0;
    std::unordered_set<std::string> banned_ips_;
    std::vector<IpRange> banned_ranges_;
    std::size_t skipped_bans_ = 0;
    bool banlist_unreadable_ = false;
    ContentWordFilter content_filter_;
    std::vector<GameRule> games_{{"psychonauts", 0}};
    std::vector<ReleaseKey> keys_ = registry_keys();
    std::unordered_set<std::string> official_only_;
    std::uint64_t official_rooms_ = 0; // since the start
    std::string banlist_path_;
    std::filesystem::file_time_type banlist_mtime_{};
    std::uintmax_t banlist_file_size_ = 0;
    bool banlist_has_mtime_ = false;
    std::string blocklist_path_;
    std::filesystem::file_time_type blocklist_mtime_{};
    std::uintmax_t blocklist_file_size_ = 0;
    bool blocklist_has_mtime_ = false;
    bool blocklist_unreadable_ = false;
    std::unordered_set<std::string> closed_rooms_;
    std::string closed_rooms_path_;
    std::filesystem::file_time_type closed_rooms_mtime_{};
    std::uintmax_t closed_rooms_file_size_ = 0;
    bool closed_rooms_has_mtime_ = false;
    bool closed_rooms_unreadable_ = false;
    std::chrono::steady_clock::time_point last_reload_check_{std::chrono::steady_clock::now()};
    std::string server_label_;
    std::string motd_;
    std::unordered_map<std::string, std::string> game_labels_;
    std::unordered_map<std::string, std::string> game_motds_;
    std::random_device random_;
    bool private_only_ = false;
    std::array<SendBudget, static_cast<std::size_t>(Answer::Count)> send_budgets_{};
    std::size_t question_bytes_ = 0; // size of the datagram being answered
    std::size_t relay_room_bytes_per_sec_ = kDefaultRelayRoomBytesPerSec;
    std::uint64_t routes_opened_ = 0;
    std::size_t max_rooms_ = kMaxRooms;
    std::chrono::milliseconds route_quiet_{12000}; // games send something every 5 seconds
    std::size_t max_control_per_sec_ = kDefaultControlRatePerSec;
    std::size_t max_relay_per_sec_ = kDefaultRelayRatePerSec;
    std::size_t max_code_guesses_ = kDefaultCodeGuessesPerMinute;
    float room_ttl_sec_ = 30.0f;
    std::size_t relay_total_bytes_per_sec_ = kDefaultRelayTotalBytesPerSec;
    ByteBudget relayed_total_;
    ByteBudget joins_total_;
    std::chrono::steady_clock::time_point started_at_{std::chrono::steady_clock::now()};
    std::uint64_t relayed_packets_ = 0;
    std::uint64_t relayed_bytes_ = 0;
    std::uint64_t rate_limited_drops_ = 0;
    std::uint64_t relay_rate_limited_drops_ = 0;
    std::uint64_t room_budget_drops_ = 0;
    std::uint64_t oversized_drops_ = 0;
    std::uint64_t full_table_drops_ = 0;
    std::uint64_t send_failures_ = 0;
};

} // namespace psynet

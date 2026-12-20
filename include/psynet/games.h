#pragma once

// Which games a server accepts, and how many rooms each may hold.

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace psynet {

// Rooms from REGISTER and REGISTER2, which have no game field, belong to this game.
inline constexpr std::string_view kLegacyGame = "psychonauts";
inline constexpr std::size_t kMaxGames = 16;
inline constexpr std::size_t kMaxTotalRooms = 1024;

inline bool is_valid_game_id(std::string_view id) {
    return !id.empty() && id.size() <= 16 && std::all_of(id.begin(), id.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
    });
}

struct GameRule {
    std::string id;
    std::size_t max_rooms = 0; // 0: an equal share of the server's rooms
};

// Parses "psychonauts, dcote:32". The number is that game's room limit.
// Returns false with a message for any mistake, so a typo can't change who is let in.
inline bool parse_games(std::string_view text, std::vector<GameRule>& out, std::string& error) {
    std::vector<GameRule> games;
    constexpr std::string_view separators = ", \t\r\n";
    std::size_t pos = 0;
    while ((pos = text.find_first_not_of(separators, pos)) != std::string_view::npos) {
        const std::size_t end = std::min(text.find_first_of(separators, pos), text.size());
        const std::string_view entry = text.substr(pos, end - pos);
        pos = end;
        const std::size_t colon = entry.find(':');
        GameRule rule{std::string(entry.substr(0, colon)), 0};
        if (!is_valid_game_id(rule.id)) {
            error = "'" + std::string(entry) + "' is not a game ID (use 1 to 16 of a-z, 0-9, - and _)";
            return false;
        }
        if (colon != std::string_view::npos) {
            const std::string_view limit = entry.substr(colon + 1);
            const auto result = std::from_chars(limit.data(), limit.data() + limit.size(), rule.max_rooms);
            if (result.ec != std::errc{} || result.ptr != limit.data() + limit.size() ||
                rule.max_rooms < 1 || rule.max_rooms > kMaxTotalRooms) {
                error = "'" + std::string(entry) + "' needs a room limit from 1 to 1024 after the colon, with no spaces";
                return false;
            }
        }
        if (std::any_of(games.begin(), games.end(), [&](const GameRule& g) { return g.id == rule.id; })) {
            error = "'" + rule.id + "' is listed twice";
            return false;
        }
        games.push_back(std::move(rule));
    }
    if (games.empty() || games.size() > kMaxGames) {
        error = "list 1 to 16 games";
        return false;
    }
    out = std::move(games);
    return true;
}

} // namespace psynet

#pragma once

#include <array>
#include <cstdint>
#include <regex>
#include <string>
#include <string_view>

namespace psynet {

struct KnownGame {
    std::string_view id;
    std::string_view display_name;
    std::uint32_t min_protocol_version;
    std::uint32_t current_protocol_version;
    std::string_view project_url;
    std::string_view level_pattern = {};
    std::string_view mode_pattern = {};
};

// Built-in game registry mirrored from games.json at the repository root.
// The numbers come from kProtocolVersion in Brain Tumbler's src/net/packet.h and MP_VERSION in DCotE Launcher's
// src/multiplayer/mp_net.h. Both games only let players with the same number play together, so min and current match.
inline constexpr std::array<KnownGame, 2> kKnownGames = {{
    {"psychonauts", "Psychonauts", 12, 12, "https://github.com/coreydwillis/brain-tumbler",
     "^[A-Z]{2}([A-Z0-9]{2}(_[A-Z0-9]{1,8})?)?$", "^[A-Za-z0-9_-]{1,24}$"},
    {"dcote", "Call of Cthulhu: Dark Corners of the Earth", 12, 12, "https://github.com/coreydwillis/DCotE-Launcher",
     "", "^[A-Za-z0-9_-]{1,24}$"},
}};

// The public keys that a game's official releases sign their rooms with, as 64 hex digits. The private half is
// only in that game's release builds. A game can have several: the old one stays until min_protocol_version
// leaves out every release that has it. CONTRIBUTING.md says how to make one. With a key in it, this looks like
//     inline constexpr std::array<GameKey, 1> kGameKeys = {{
//         {"mygame", 1, "<64 hex digits>"},
//     }};
struct GameKey {
    std::string_view game;
    unsigned number;
    std::string_view public_key;
};
inline constexpr std::array<GameKey, 1> kGameKeys = {{
    {"psychonauts", 1, "c6da3ff966c90bd334d68c3ade597d73d3025ef5043dffb0022871f4e2f04244"},
}};

inline const KnownGame* find_known_game(std::string_view id) {
    for (const auto& game : kKnownGames) {
        if (game.id == id) return &game;
    }
    return nullptr;
}

inline std::string_view game_display_name(std::string_view id) {
    if (const KnownGame* known = find_known_game(id)) {
        return known->display_name;
    }
    return id;
}

inline bool is_upper_ascii(char c) {
    return c >= 'A' && c <= 'Z';
}

inline bool is_upper_alnum_ascii(char c) {
    return is_upper_ascii(c) || (c >= '0' && c <= '9');
}

inline bool is_loose_mode_token(std::string_view mode) {
    if (mode.empty() || mode.size() > 24) return false;
    for (char c : mode) {
        const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
        if (!ok) return false;
    }
    return true;
}

inline bool matches_registry_pattern(std::string_view pattern, std::string_view value) {
    if (pattern.empty()) return !value.empty();
    if (pattern == "^[A-Z]{2}([A-Z0-9]{2}(_[A-Z0-9]{1,8})?)?$") {
        // Fast path for Psychonauts level codes (e.g. CU, CAMA, MMI1, CAMA_NIGHT).
        if (value.size() == 2) {
            return is_upper_ascii(value[0]) && is_upper_ascii(value[1]);
        }
        if (value.size() < 4 || !is_upper_ascii(value[0]) || !is_upper_ascii(value[1]) ||
            !is_upper_alnum_ascii(value[2]) || !is_upper_alnum_ascii(value[3])) {
            return false;
        }
        if (value.size() == 4) return true;
        if (value[4] != '_' || value.size() < 6 || value.size() > 13) return false;
        for (std::size_t i = 5; i < value.size(); ++i) {
            if (!is_upper_alnum_ascii(value[i])) return false;
        }
        return true;
    }
    if (pattern == "^[A-Za-z0-9_-]{1,24}$") {
        return is_loose_mode_token(value);
    }
    const std::regex re(pattern.data(), pattern.size(), std::regex::ECMAScript);
    return std::regex_match(value.begin(), value.end(), re);
}

// Strict level code check driven by KnownGame::level_pattern (mirrored from games.json).
inline bool is_valid_level_for_game(std::string_view game_id, std::string_view level) {
    const KnownGame* known = find_known_game(game_id);
    if (!known || known->level_pattern.empty()) return !level.empty();
    return matches_registry_pattern(known->level_pattern, level);
}

// Loose mode check driven by KnownGame::mode_pattern so mods with custom modes continue to list.
inline bool is_valid_mode_for_game(std::string_view game_id, std::string_view mode) {
    const KnownGame* known = find_known_game(game_id);
    if (!known || known->mode_pattern.empty()) return is_loose_mode_token(mode);
    return matches_registry_pattern(known->mode_pattern, mode);
}

} // namespace psynet

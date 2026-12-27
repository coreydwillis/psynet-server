#pragma once

#include <array>
#include <cstdint>
#include <string_view>

namespace psynet {

struct KnownGame {
    std::string_view id;
    std::string_view display_name;
    std::uint32_t min_protocol_version;
    std::uint32_t current_protocol_version;
    std::string_view project_url;
};

// Built-in game registry mirrored from games.json at the repository root.
// The numbers come from kProtocolVersion in Brain Tumbler's src/net/packet.h and MP_VERSION in DCotE Launcher's
// src/multiplayer/mp_net.h. Both games only let players with the same number play together, so min and current match.
inline constexpr std::array<KnownGame, 2> kKnownGames = {{
    {"psychonauts", "Psychonauts", 5, 5, "https://github.com/coreydwillis/brain-tumbler"},
    {"dcote", "Call of Cthulhu: Dark Corners of the Earth", 12, 12, "https://github.com/coreydwillis/DCotE-Launcher"},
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

} // namespace psynet

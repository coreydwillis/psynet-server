#pragma once

// How an official release shows that it's one. A game's release builds hold a private key, and servers
// know the public one (game_registry.h). docs/protocol.md has the messages. Games can use this too:
// link psynet::signature.
//
// The keys are Ed25519, so a game in another language can use any library for it.

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace psynet {

using SigningKey = std::array<std::uint8_t, 32>; // private: never print, send or save it
using PublicKey = std::array<std::uint8_t, 32>;

inline constexpr unsigned kMaxKeyNumber = 65535;

std::optional<PublicKey> read_public_key(std::string_view hex); // 64 lowercase hex digits
// PSYNET_RELEASE_KEY as scripts/make_game_key.py writes it: the key's number, a colon and 64 hex digits
struct ReleaseSigner {
    unsigned number = 0;
    SigningKey key{};
};
std::optional<ReleaseSigner> read_release_key(std::string_view text);
PublicKey public_key_of(const SigningKey& key);

// What is signed. The token is the server's, works for one address and a few seconds, so a signature
// is no use to anyone else or later.
std::string room_signature_text(std::string_view game, unsigned key_number, std::string_view code, std::string_view token);

// 128 hex digits
std::string sign_room(const SigningKey& key, std::string_view game, unsigned key_number, std::string_view code,
                      std::string_view token);
bool check_room_signature(const PublicKey& key, std::string_view game, unsigned key_number, std::string_view code,
                          std::string_view token, std::string_view signature);

} // namespace psynet

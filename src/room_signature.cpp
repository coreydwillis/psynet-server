#include "psynet/room_signature.h"

#include "../third_party/monocypher/monocypher-ed25519.h"
#include "../third_party/monocypher/monocypher.h"

#include <charconv>
#include <cstddef>
#include <system_error>

namespace psynet {
namespace {

template <std::size_t N>
std::optional<std::array<std::uint8_t, N>> read_hex(std::string_view hex) {
    if (hex.size() != N * 2) return std::nullopt;
    std::array<std::uint8_t, N> out{};
    for (std::size_t i = 0; i < hex.size(); ++i) {
        const char c = hex[i];
        const int digit = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
        if (digit < 0) return std::nullopt;
        out[i / 2] = static_cast<std::uint8_t>(out[i / 2] << 4 | digit);
    }
    return out;
}

const std::uint8_t* bytes(const std::string& text) { return reinterpret_cast<const std::uint8_t*>(text.data()); }

// The library's own form of the key, which is wiped when it's done with
struct KeyPair {
    std::array<std::uint8_t, 64> secret{};
    PublicKey open{};

    explicit KeyPair(SigningKey seed) { crypto_ed25519_key_pair(secret.data(), open.data(), seed.data()); } // wipes seed
    ~KeyPair() { crypto_wipe(secret.data(), secret.size()); }
    KeyPair(const KeyPair&) = delete;
    KeyPair& operator=(const KeyPair&) = delete;
};

} // namespace

std::optional<PublicKey> read_public_key(std::string_view hex) { return read_hex<32>(hex); }

std::optional<ReleaseSigner> read_release_key(std::string_view text) {
    ReleaseSigner out;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), out.number);
    if (error != std::errc{} || end == text.data() + text.size() || *end != ':' || out.number < 1 || out.number > kMaxKeyNumber) {
        return std::nullopt;
    }
    const auto key = read_hex<32>(text.substr(static_cast<std::size_t>(end - text.data()) + 1));
    if (!key) return std::nullopt;
    out.key = *key;
    return out;
}

PublicKey public_key_of(const SigningKey& key) { return KeyPair(key).open; }

std::string room_signature_text(std::string_view game, unsigned key_number, std::string_view code, std::string_view token) {
    std::string text = "PSYNET-ROOM-1|";
    text.append(game).append("|").append(std::to_string(key_number)).append("|").append(code).append("|").append(token);
    return text;
}

std::string sign_room(const SigningKey& key, std::string_view game, unsigned key_number, std::string_view code,
                      std::string_view token) {
    const KeyPair pair(key);
    const std::string text = room_signature_text(game, key_number, code, token);
    std::array<std::uint8_t, 64> signature{};
    crypto_ed25519_sign(signature.data(), pair.secret.data(), bytes(text), text.size());
    std::string hex;
    for (const std::uint8_t b : signature) {
        hex.push_back("0123456789abcdef"[b >> 4]);
        hex.push_back("0123456789abcdef"[b & 15]);
    }
    return hex;
}

bool check_room_signature(const PublicKey& key, std::string_view game, unsigned key_number, std::string_view code,
                          std::string_view token, std::string_view signature) {
    const auto raw = read_hex<64>(signature);
    if (!raw) return false;
    const std::string text = room_signature_text(game, key_number, code, token);
    return crypto_ed25519_check(raw->data(), key.data(), bytes(text), text.size()) == 0;
}

} // namespace psynet

#pragma once

#include <cstdint>
#include <string_view>

namespace psynet {

inline bool read_utf8(std::string_view text, std::size_t& pos, std::uint32_t& cp) {
    const auto first = static_cast<unsigned char>(text[pos++]);
    if (first < 0x80) { cp = first; return true; }
    const unsigned count = first >= 0xf0 ? 3 : first >= 0xe0 ? 2 : 1;
    if (first < 0xc2 || first > 0xf4 || text.size() - pos < count) return false;
    cp = first & (0x7f >> (count + 1));
    for (unsigned i = 0; i < count; ++i) {
        const auto byte = static_cast<unsigned char>(text[pos++]);
        if ((byte & 0xc0) != 0x80) return false;
        cp = (cp << 6) | (byte & 0x3f);
    }
    const std::uint32_t minimum[] = {0, 0x80, 0x800, 0x10000};
    return cp >= minimum[count] && cp <= 0x10ffff && !(cp >= 0xd800 && cp <= 0xdfff);
}

inline bool allowed_public_name_character(std::uint32_t cp) {
    return cp >= 0x20 && !(cp >= 0x7f && cp <= 0x9f) && cp != '|' &&
           cp != 0xad && cp != 0x61c && cp != 0xfeff &&
           !(cp >= 0x200b && cp <= 0x200f) && !(cp >= 0x2028 && cp <= 0x202e) &&
           !(cp >= 0x2060 && cp <= 0x206f) && !(cp >= 0xe0000 && cp <= 0xe007f) &&
           !(cp >= 0xfdd0 && cp <= 0xfdef) && (cp & 0xffff) < 0xfffe;
}

// Limits are UTF-8 bytes because these strings occupy bounded UDP fields.
inline bool valid_public_name(std::string_view text, std::size_t limit) {
    if (text.size() > limit) return false;
    for (std::size_t pos = 0; pos < text.size();) {
        std::uint32_t cp = 0;
        if (!read_utf8(text, pos, cp) || !allowed_public_name_character(cp)) return false;
    }
    return true;
}

} // namespace psynet

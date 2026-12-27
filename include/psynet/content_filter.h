#pragma once

#include "psynet/public_name.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace psynet {

class ContentWordFilter {
public:
    static constexpr const char* BUNDLED_NAMES = "nigger\nniggers\nnigga\nniggas\nfaggot\nfaggots\nkike\nkikes\nchink\nchinks\nspic\nspics\ntranny\ntrannies\nshemale\nshemales\nladyboy\nladyboys\ntroon\ntroons\nkill all trans\nkill trans\nkill trannies\ndie tranny\ndie trannies\nanti trans\ntrans are sick\ntrans are freaks\nretard\nretards\nretarded\nwhite power\nwhite supremacy\nheil hitler\nsieg heil\ngas the jews\nkill all jews\nneo nazi\nkill yourself\nkillyourself\ngo die\nkys\ni will kill you\ni will rape you\nrape\nrapist\ndox you\nswat you\nfuck\nfucker\nfucking\nmotherfucker\nshit\nbullshit\nshithead\nasshole\nbitch\ncunt\ndickhead\ncock\npussy\nblowjob\nporn\npornhub\nhentai\nchild porn\nsend nudes\npsycoopdx staff\npsycoopdx admin\nofficial psycoopdx\npsynet staff\npsynet admin\nofficial psynet\nsteam support\nsend password\nfree steam keys\nnig ger\nn i g g e r\nnigg er\nnigguh\nnig guh\nfag got\nf a g g o t\nfa ggot\nwhite p o w e r\ns i e g heil";
    ContentWordFilter() {
        load_from_text(BUNDLED_NAMES);
    }

    static constexpr std::size_t kMaxBlocklistEntries = 20000;

    void reset_to_bundled() {
        load_from_text(BUNDLED_NAMES);
    }

    void load_extra_text(const std::string& text) {
        load_from_text(std::string(BUNDLED_NAMES) + "\n" + text);
    }

    bool load_from_file(const std::string& path) {
        std::ifstream in(path);
        if (!in.is_open()) return false;
        std::string text(512 * 1024 + 1, '\0');
        in.read(text.data(), static_cast<std::streamsize>(text.size()));
        if (in.bad() || in.gcount() == static_cast<std::streamsize>(text.size())) return false;
        text.resize(static_cast<std::size_t>(in.gcount()));
        ContentWordFilter updated;
        updated.load_extra_text(text);
        *this = std::move(updated);
        return true;
    }

    void load_from_text(const std::string& text) {
        single_words_.clear();
        collapsed_words_.clear();
        phrases_.clear();
        std::unordered_set<std::string> seen_phrases;
        std::size_t pos = 0;
        std::size_t count = 0;
        while (pos < text.size() && count < kMaxBlocklistEntries) {
            const std::size_t nl = text.find('\n', pos);
            std::string line = (nl == std::string::npos) ? text.substr(pos) : text.substr(pos, nl - pos);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (!line.empty() && line[0] != '#') {
                const std::string norm = normalize_text(line);
                if (norm.size() >= 2) {
                    if (norm.find(' ') != std::string::npos) {
                        if (seen_phrases.insert(norm).second) {
                            phrases_.push_back(norm);
                            ++count;
                        }
                    } else if (single_words_.insert(norm).second) {
                        if (norm.size() >= 4) {
                            const std::string collapsed = collapse_runs(norm);
                            if (collapsed.size() >= 4) {
                                collapsed_words_.insert(collapsed);
                            }
                        }
                        ++count;
                    }
                }
            }
            if (nl == std::string::npos) break;
            pos = nl + 1;
        }
    }

    std::size_t size() const { return single_words_.size() + phrases_.size(); }
    bool empty() const { return single_words_.empty() && phrases_.empty(); }

    static bool is_combining_mark(std::uint32_t cp) {
        if (cp < 0x00ad) return false;
        struct Range { std::uint32_t lo; std::uint32_t hi; };
        // Unicode 15.0.0 General Categories Mn, Me, Mc, Cf (323 ranges)
        static constexpr Range kRanges[] = {
            {0x00ad, 0x00ad}, {0x0300, 0x036f}, {0x0483, 0x0489}, {0x0591, 0x05bd}, {0x05bf, 0x05bf}, {0x05c1, 0x05c2},
            {0x05c4, 0x05c5}, {0x05c7, 0x05c7}, {0x0600, 0x0605}, {0x0610, 0x061a}, {0x061c, 0x061c}, {0x064b, 0x065f},
            {0x0670, 0x0670}, {0x06d6, 0x06dd}, {0x06df, 0x06e4}, {0x06e7, 0x06e8}, {0x06ea, 0x06ed}, {0x070f, 0x070f},
            {0x0711, 0x0711}, {0x0730, 0x074a}, {0x07a6, 0x07b0}, {0x07eb, 0x07f3}, {0x07fd, 0x07fd}, {0x0816, 0x0819},
            {0x081b, 0x0823}, {0x0825, 0x0827}, {0x0829, 0x082d}, {0x0859, 0x085b}, {0x0890, 0x0891}, {0x0898, 0x089f},
            {0x08ca, 0x0903}, {0x093a, 0x093c}, {0x093e, 0x094f}, {0x0951, 0x0957}, {0x0962, 0x0963}, {0x0981, 0x0983},
            {0x09bc, 0x09bc}, {0x09be, 0x09c4}, {0x09c7, 0x09c8}, {0x09cb, 0x09cd}, {0x09d7, 0x09d7}, {0x09e2, 0x09e3},
            {0x09fe, 0x09fe}, {0x0a01, 0x0a03}, {0x0a3c, 0x0a3c}, {0x0a3e, 0x0a42}, {0x0a47, 0x0a48}, {0x0a4b, 0x0a4d},
            {0x0a51, 0x0a51}, {0x0a70, 0x0a71}, {0x0a75, 0x0a75}, {0x0a81, 0x0a83}, {0x0abc, 0x0abc}, {0x0abe, 0x0ac5},
            {0x0ac7, 0x0ac9}, {0x0acb, 0x0acd}, {0x0ae2, 0x0ae3}, {0x0afa, 0x0aff}, {0x0b01, 0x0b03}, {0x0b3c, 0x0b3c},
            {0x0b3e, 0x0b44}, {0x0b47, 0x0b48}, {0x0b4b, 0x0b4d}, {0x0b55, 0x0b57}, {0x0b62, 0x0b63}, {0x0b82, 0x0b82},
            {0x0bbe, 0x0bc2}, {0x0bc6, 0x0bc8}, {0x0bca, 0x0bcd}, {0x0bd7, 0x0bd7}, {0x0c00, 0x0c04}, {0x0c3c, 0x0c3c},
            {0x0c3e, 0x0c44}, {0x0c46, 0x0c48}, {0x0c4a, 0x0c4d}, {0x0c55, 0x0c56}, {0x0c62, 0x0c63}, {0x0c81, 0x0c83},
            {0x0cbc, 0x0cbc}, {0x0cbe, 0x0cc4}, {0x0cc6, 0x0cc8}, {0x0cca, 0x0ccd}, {0x0cd5, 0x0cd6}, {0x0ce2, 0x0ce3},
            {0x0cf3, 0x0cf3}, {0x0d00, 0x0d03}, {0x0d3b, 0x0d3c}, {0x0d3e, 0x0d44}, {0x0d46, 0x0d48}, {0x0d4a, 0x0d4d},
            {0x0d57, 0x0d57}, {0x0d62, 0x0d63}, {0x0d81, 0x0d83}, {0x0dca, 0x0dca}, {0x0dcf, 0x0dd4}, {0x0dd6, 0x0dd6},
            {0x0dd8, 0x0ddf}, {0x0df2, 0x0df3}, {0x0e31, 0x0e31}, {0x0e34, 0x0e3a}, {0x0e47, 0x0e4e}, {0x0eb1, 0x0eb1},
            {0x0eb4, 0x0ebc}, {0x0ec8, 0x0ece}, {0x0f18, 0x0f19}, {0x0f35, 0x0f35}, {0x0f37, 0x0f37}, {0x0f39, 0x0f39},
            {0x0f3e, 0x0f3f}, {0x0f71, 0x0f84}, {0x0f86, 0x0f87}, {0x0f8d, 0x0f97}, {0x0f99, 0x0fbc}, {0x0fc6, 0x0fc6},
            {0x102b, 0x103e}, {0x1056, 0x1059}, {0x105e, 0x1060}, {0x1062, 0x1064}, {0x1067, 0x106d}, {0x1071, 0x1074},
            {0x1082, 0x108d}, {0x108f, 0x108f}, {0x109a, 0x109d}, {0x135d, 0x135f}, {0x1712, 0x1715}, {0x1732, 0x1734},
            {0x1752, 0x1753}, {0x1772, 0x1773}, {0x17b4, 0x17d3}, {0x17dd, 0x17dd}, {0x180b, 0x180f}, {0x1885, 0x1886},
            {0x18a9, 0x18a9}, {0x1920, 0x192b}, {0x1930, 0x193b}, {0x1a17, 0x1a1b}, {0x1a55, 0x1a5e}, {0x1a60, 0x1a7c},
            {0x1a7f, 0x1a7f}, {0x1ab0, 0x1ace}, {0x1b00, 0x1b04}, {0x1b34, 0x1b44}, {0x1b6b, 0x1b73}, {0x1b80, 0x1b82},
            {0x1ba1, 0x1bad}, {0x1be6, 0x1bf3}, {0x1c24, 0x1c37}, {0x1cd0, 0x1cd2}, {0x1cd4, 0x1ce8}, {0x1ced, 0x1ced},
            {0x1cf4, 0x1cf4}, {0x1cf7, 0x1cf9}, {0x1dc0, 0x1dff}, {0x200b, 0x200f}, {0x202a, 0x202e}, {0x2060, 0x2064},
            {0x2066, 0x206f}, {0x20d0, 0x20f0}, {0x2cef, 0x2cf1}, {0x2d7f, 0x2d7f}, {0x2de0, 0x2dff}, {0x302a, 0x302f},
            {0x3099, 0x309a}, {0xa66f, 0xa672}, {0xa674, 0xa67d}, {0xa69e, 0xa69f}, {0xa6f0, 0xa6f1}, {0xa802, 0xa802},
            {0xa806, 0xa806}, {0xa80b, 0xa80b}, {0xa823, 0xa827}, {0xa82c, 0xa82c}, {0xa880, 0xa881}, {0xa8b4, 0xa8c5},
            {0xa8e0, 0xa8f1}, {0xa8ff, 0xa8ff}, {0xa926, 0xa92d}, {0xa947, 0xa953}, {0xa980, 0xa983}, {0xa9b3, 0xa9c0},
            {0xa9e5, 0xa9e5}, {0xaa29, 0xaa36}, {0xaa43, 0xaa43}, {0xaa4c, 0xaa4d}, {0xaa7b, 0xaa7d}, {0xaab0, 0xaab0},
            {0xaab2, 0xaab4}, {0xaab7, 0xaab8}, {0xaabe, 0xaabf}, {0xaac1, 0xaac1}, {0xaaeb, 0xaaef}, {0xaaf5, 0xaaf6},
            {0xabe3, 0xabea}, {0xabec, 0xabed}, {0xfb1e, 0xfb1e}, {0xfe00, 0xfe0f}, {0xfe20, 0xfe2f}, {0xfeff, 0xfeff},
            {0xfff9, 0xfffb}, {0x101fd, 0x101fd}, {0x102e0, 0x102e0}, {0x10376, 0x1037a}, {0x10a01, 0x10a03}, {0x10a05, 0x10a06},
            {0x10a0c, 0x10a0f}, {0x10a38, 0x10a3a}, {0x10a3f, 0x10a3f}, {0x10ae5, 0x10ae6}, {0x10d24, 0x10d27}, {0x10eab, 0x10eac},
            {0x10efd, 0x10eff}, {0x10f46, 0x10f50}, {0x10f82, 0x10f85}, {0x11000, 0x11002}, {0x11038, 0x11046}, {0x11070, 0x11070},
            {0x11073, 0x11074}, {0x1107f, 0x11082}, {0x110b0, 0x110ba}, {0x110bd, 0x110bd}, {0x110c2, 0x110c2}, {0x110cd, 0x110cd},
            {0x11100, 0x11102}, {0x11127, 0x11134}, {0x11145, 0x11146}, {0x11173, 0x11173}, {0x11180, 0x11182}, {0x111b3, 0x111c0},
            {0x111c9, 0x111cc}, {0x111ce, 0x111cf}, {0x1122c, 0x11237}, {0x1123e, 0x1123e}, {0x11241, 0x11241}, {0x112df, 0x112ea},
            {0x11300, 0x11303}, {0x1133b, 0x1133c}, {0x1133e, 0x11344}, {0x11347, 0x11348}, {0x1134b, 0x1134d}, {0x11357, 0x11357},
            {0x11362, 0x11363}, {0x11366, 0x1136c}, {0x11370, 0x11374}, {0x11435, 0x11446}, {0x1145e, 0x1145e}, {0x114b0, 0x114c3},
            {0x115af, 0x115b5}, {0x115b8, 0x115c0}, {0x115dc, 0x115dd}, {0x11630, 0x11640}, {0x116ab, 0x116b7}, {0x1171d, 0x1172b},
            {0x1182c, 0x1183a}, {0x11930, 0x11935}, {0x11937, 0x11938}, {0x1193b, 0x1193e}, {0x11940, 0x11940}, {0x11942, 0x11943},
            {0x119d1, 0x119d7}, {0x119da, 0x119e0}, {0x119e4, 0x119e4}, {0x11a01, 0x11a0a}, {0x11a33, 0x11a39}, {0x11a3b, 0x11a3e},
            {0x11a47, 0x11a47}, {0x11a51, 0x11a5b}, {0x11a8a, 0x11a99}, {0x11c2f, 0x11c36}, {0x11c38, 0x11c3f}, {0x11c92, 0x11ca7},
            {0x11ca9, 0x11cb6}, {0x11d31, 0x11d36}, {0x11d3a, 0x11d3a}, {0x11d3c, 0x11d3d}, {0x11d3f, 0x11d45}, {0x11d47, 0x11d47},
            {0x11d8a, 0x11d8e}, {0x11d90, 0x11d91}, {0x11d93, 0x11d97}, {0x11ef3, 0x11ef6}, {0x11f00, 0x11f01}, {0x11f03, 0x11f03},
            {0x11f34, 0x11f3a}, {0x11f3e, 0x11f42}, {0x13430, 0x13440}, {0x13447, 0x13455}, {0x16af0, 0x16af4}, {0x16b30, 0x16b36},
            {0x16f4f, 0x16f4f}, {0x16f51, 0x16f87}, {0x16f8f, 0x16f92}, {0x16fe4, 0x16fe4}, {0x16ff0, 0x16ff1}, {0x1bc9d, 0x1bc9e},
            {0x1bca0, 0x1bca3}, {0x1cf00, 0x1cf2d}, {0x1cf30, 0x1cf46}, {0x1d165, 0x1d169}, {0x1d16d, 0x1d182}, {0x1d185, 0x1d18b},
            {0x1d1aa, 0x1d1ad}, {0x1d242, 0x1d244}, {0x1da00, 0x1da36}, {0x1da3b, 0x1da6c}, {0x1da75, 0x1da75}, {0x1da84, 0x1da84},
            {0x1da9b, 0x1da9f}, {0x1daa1, 0x1daaf}, {0x1e000, 0x1e006}, {0x1e008, 0x1e018}, {0x1e01b, 0x1e021}, {0x1e023, 0x1e024},
            {0x1e026, 0x1e02a}, {0x1e08f, 0x1e08f}, {0x1e130, 0x1e136}, {0x1e2ae, 0x1e2ae}, {0x1e2ec, 0x1e2ef}, {0x1e4ec, 0x1e4ef},
            {0x1e8d0, 0x1e8d6}, {0x1e944, 0x1e94a}, {0xe0001, 0xe0001}, {0xe0020, 0xe007f}, {0xe0100, 0xe01ef},
        };
        const auto* end = kRanges + (sizeof(kRanges) / sizeof(kRanges[0]));
        const auto* it = std::lower_bound(kRanges, end, cp, [](const Range& r, std::uint32_t v) { return r.hi < v; });
        return it != end && cp >= it->lo && cp <= it->hi;
    }

    // Folds fullwidth ASCII, precomposed Latin diacritics, and common Cyrillic/Greek lookalikes to lowercase ASCII.
    static char fold_confusable(std::uint32_t cp) {
        if (cp >= 0xff01 && cp <= 0xff5e) cp -= 0xfee0;
        if (cp <= 127) return static_cast<char>(std::tolower(static_cast<unsigned char>(cp)));
        switch (cp) {
            // Latin-1 Supplement & Latin Extended-A diacritics
            case 0x00c0: case 0x00c1: case 0x00c2: case 0x00c3: case 0x00c4: case 0x00c5:
            case 0x00e0: case 0x00e1: case 0x00e2: case 0x00e3: case 0x00e4: case 0x00e5:
            case 0x0100: case 0x0101: case 0x0102: case 0x0103: case 0x0104: case 0x0105:
            case 0x0410: case 0x0430: case 0x0391: case 0x03b1: // Cyrillic А/а, Greek Α/α
                return 'a';
            case 0x0412: case 0x0432: case 0x0392: case 0x03b2: // Cyrillic В/в, Greek Β/β
                return 'b';
            case 0x00c7: case 0x00e7: case 0x0106: case 0x0107: case 0x0108: case 0x0109:
            case 0x010a: case 0x010b: case 0x010c: case 0x010d:
            case 0x0421: case 0x0441: // Cyrillic С/с
                return 'c';
            case 0x010e: case 0x010f: case 0x0110: case 0x0111:
                return 'd';
            case 0x00c8: case 0x00c9: case 0x00ca: case 0x00cb:
            case 0x00e8: case 0x00e9: case 0x00ea: case 0x00eb:
            case 0x0112: case 0x0113: case 0x0114: case 0x0115: case 0x0116: case 0x0117:
            case 0x0118: case 0x0119: case 0x011a: case 0x011b:
            case 0x0415: case 0x0435: case 0x0401: case 0x0451: case 0x0395: case 0x03b5: // Cyrillic Е/е/Ё/ё, Greek Ε/ε
                return 'e';
            case 0x011c: case 0x011d: case 0x011e: case 0x011f: case 0x0120: case 0x0121:
            case 0x0122: case 0x0123:
                return 'g';
            case 0x0124: case 0x0125: case 0x0126: case 0x0127:
            case 0x041d: case 0x043d: case 0x0397: case 0x03b7: // Cyrillic Н/н, Greek Η/η
                return 'h';
            case 0x00cc: case 0x00cd: case 0x00ce: case 0x00cf:
            case 0x00ec: case 0x00ed: case 0x00ee: case 0x00ef:
            case 0x0128: case 0x0129: case 0x012a: case 0x012b: case 0x012c: case 0x012d:
            case 0x012e: case 0x012f: case 0x0130: case 0x0131:
            case 0x0406: case 0x0456: case 0x0407: case 0x0457: case 0x0399: case 0x03b9: // Cyrillic І/і/Ї/ї, Greek Ι/ι
                return 'i';
            case 0x0134: case 0x0135: case 0x0408: case 0x0458: // Cyrillic Ј/ј
                return 'j';
            case 0x0136: case 0x0137: case 0x041a: case 0x043a: case 0x039a: case 0x03ba: // Cyrillic К/к, Greek Κ/κ
                return 'k';
            case 0x0139: case 0x013a: case 0x013b: case 0x013c: case 0x013d: case 0x013e:
            case 0x013f: case 0x0140: case 0x0141: case 0x0142:
                return 'l';
            case 0x041c: case 0x043c: case 0x039c: case 0x03bc: // Cyrillic М/м, Greek Μ/μ
                return 'm';
            case 0x00d1: case 0x00f1: case 0x0143: case 0x0144: case 0x0145: case 0x0146:
            case 0x0147: case 0x0148: case 0x039d: case 0x03bd: // Greek Ν/ν
                return 'n';
            case 0x00d2: case 0x00d3: case 0x00d4: case 0x00d5: case 0x00d6: case 0x00d8:
            case 0x00f2: case 0x00f3: case 0x00f4: case 0x00f5: case 0x00f6: case 0x00f8:
            case 0x014c: case 0x014d: case 0x014e: case 0x014f: case 0x0150: case 0x0151:
            case 0x041e: case 0x043e: case 0x039f: case 0x03bf: // Cyrillic О/о, Greek Ο/ο
                return 'o';
            case 0x0420: case 0x0440: case 0x03a1: case 0x03c1: // Cyrillic Р/р, Greek Ρ/ρ
                return 'p';
            case 0x0154: case 0x0155: case 0x0156: case 0x0157: case 0x0158: case 0x0159:
                return 'r';
            case 0x00df: case 0x015a: case 0x015b: case 0x015c: case 0x015d: case 0x015e:
            case 0x015f: case 0x0160: case 0x0161: case 0x0405: case 0x0455: // ß, Cyrillic Ѕ/ѕ
                return 's';
            case 0x0162: case 0x0163: case 0x0164: case 0x0165: case 0x0166: case 0x0167:
            case 0x0422: case 0x0442: case 0x03a4: case 0x03c4: // Cyrillic Т/т, Greek Τ/τ
                return 't';
            case 0x00d9: case 0x00da: case 0x00db: case 0x00dc:
            case 0x00f9: case 0x00fa: case 0x00fb: case 0x00fc:
            case 0x0168: case 0x0169: case 0x016a: case 0x016b: case 0x016c: case 0x016d:
            case 0x016e: case 0x016f: case 0x0170: case 0x0171: case 0x0172: case 0x0173:
            case 0x03a5: case 0x03c5: // Greek Υ/υ
                return 'u';
            case 0x0174: case 0x0175:
                return 'w';
            case 0x0425: case 0x0445: case 0x03a7: case 0x03c7: // Cyrillic Х/х, Greek Χ/χ
                return 'x';
            case 0x00dd: case 0x00fd: case 0x00ff: case 0x0176: case 0x0177: case 0x0178:
            case 0x0423: case 0x0443: // Cyrillic У/у
                return 'y';
            case 0x0179: case 0x017a: case 0x017b: case 0x017c: case 0x017d: case 0x017e:
            case 0x0396: case 0x03b6: // Greek Ζ/ζ
                return 'z';
            default:
                return ' ';
        }
    }

    static std::string collapse_runs(const std::string& s) {
        std::string out;
        out.reserve(s.size());
        for (char c : s) {
            if (out.empty() || out.back() != c) out.push_back(c);
        }
        return out;
    }

    // Normalizes case, strips combining marks, folds diacritics/homoglyphs and leetspeak
    // (0->o, 1->i, 3->e, 4->a, @->a, $->s, 5->s, 7->t, in-word !->i), and turns punctuation into word boundaries.
    static std::string normalize_text(const std::string& raw) {
        std::string folded;
        folded.reserve(raw.size());
        for (std::size_t pos = 0; pos < raw.size();) {
            std::uint32_t cp = 0;
            if (!read_utf8(raw, pos, cp)) cp = ' ';
            if (is_combining_mark(cp)) continue;
            folded.push_back(fold_confusable(cp));
        }

        const auto is_word_char = [](char c) {
            return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '@' || c == '$';
        };

        std::string out;
        out.reserve(folded.size());
        bool prev_space = true;
        for (std::size_t i = 0; i < folded.size(); ++i) {
            char m = folded[i];
            if (m == '!' && i > 0 && i + 1 < folded.size() && is_word_char(folded[i - 1]) && is_word_char(folded[i + 1])) {
                m = 'i';
            } else if (m == '@' || m == '4') m = 'a';
            else if (m == '3') m = 'e';
            else if (m == '1') m = 'i';
            else if (m == '0') m = 'o';
            else if (m == '$' || m == '5') m = 's';
            else if (m == '7') m = 't';

            if ((m >= 'a' && m <= 'z') || (m >= '0' && m <= '9')) {
                out.push_back(m);
                prev_space = false;
            } else if (!prev_space) {
                out.push_back(' ');
                prev_space = true;
            }
        }
        while (!out.empty() && out.back() == ' ') out.pop_back();
        return out;
    }

    // Splits a name where two neighbors aren't halves of one word: after an ending such as the 's in "Raz's hit",
    // and around a number of its own such as "5 hit". Joining those would block ordinary names.
    static std::vector<std::string> split_for_pairs(const std::string& raw) {
        const auto is_letter = [](char c) { return std::isalpha(static_cast<unsigned char>(c)) != 0; };
        const auto is_digit = [](char c) { return std::isdigit(static_cast<unsigned char>(c)) != 0; };
        // Any byte of a non-English letter counts as part of a word.
        const auto in_word = [&](char c) { return is_letter(c) || is_digit(c) || static_cast<unsigned char>(c) >= 0x80; };
        std::string text;
        text.reserve(raw.size());
        for (std::size_t i = 0; i < raw.size(); ++i) {
            const std::string_view rest = std::string_view(raw).substr(i);
            if (rest.starts_with("\xE2\x80\x99") || rest.starts_with("\xE2\x80\x98")) { // curly apostrophes
                text.push_back('\'');
                i += 2;
            } else {
                text.push_back(raw[i]);
            }
        }
        std::vector<std::string> out(1);
        for (std::size_t i = 0; i < text.size();) {
            std::size_t skip = 0;
            if (text[i] == '\'' && i > 0 && in_word(text[i - 1])) {
                std::string ending;
                std::size_t end = i + 1;
                while (end < text.size() && is_letter(text[end]) && ending.size() < 3) {
                    ending.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(text[end++]))));
                }
                static constexpr std::string_view endings[] = {"s", "t", "d", "m", "ll", "re", "ve"};
                if ((end == text.size() || !in_word(text[end])) &&
                    std::find(std::begin(endings), std::end(endings), ending) != std::end(endings)) {
                    skip = end - i;
                }
            } else if (is_digit(text[i]) && (i == 0 || !in_word(text[i - 1]))) {
                std::size_t end = i;
                while (end < text.size() && is_digit(text[end])) ++end;
                if (end == text.size() || !in_word(text[end])) skip = end - i;
            }
            if (skip) {
                out.emplace_back();
                i += skip;
            } else {
                out.back().push_back(text[i++]);
            }
        }
        return out;
    }

    // Returns true if candidate text contains a blocked word (whole-token, stretched, adjacent split, or compact match)
    // or blocked multi-word phrase.
    bool contains_blocked(const std::string& candidate) const {
        if (empty() || candidate.empty()) return false;
        const std::string norm = normalize_text(candidate);
        if (norm.empty()) return false;

        // 1. Check multi-word phrases on word boundaries (" " + norm + " ")
        const std::string padded = " " + norm + " ";
        for (const auto& phrase : phrases_) {
            if (padded.find(" " + phrase + " ") != std::string::npos) {
                return true;
            }
        }

        // 2. Tokenize and check individual tokens (whole-word + stretched repeated-character forms)
        std::vector<std::string> tokens;
        for (std::size_t pos = 0; pos < norm.size();) {
            const std::size_t sp = norm.find(' ', pos);
            std::string tok = (sp == std::string::npos) ? norm.substr(pos) : norm.substr(pos, sp - pos);
            if (!tok.empty()) {
                if (matches_single_or_stretched(tok)) return true;
                tokens.push_back(std::move(tok));
            }
            if (sp == std::string::npos) break;
            pos = sp + 1;
        }

        // 3. Join runs of >= 3 consecutive 1-character tokens (catches "my f.u.c.k room", "hi n-i-g-g-e-r")
        for (std::size_t i = 0; i < tokens.size();) {
            if (tokens[i].size() == 1) {
                std::size_t j = i;
                std::string run;
                while (j < tokens.size() && tokens[j].size() == 1) {
                    run.push_back(tokens[j][0]);
                    ++j;
                }
                if (run.size() >= 3 && matches_single_or_stretched(run)) {
                    return true;
                }
                i = j;
            } else {
                ++i;
            }
        }

        // 4. Check adjacent 2-token pairs (catches "my fu_ck room", "hi nigg-er")
        for (const std::string& piece : split_for_pairs(candidate)) {
            std::string before;
            std::istringstream words(normalize_text(piece));
            for (std::string word; words >> word; before = word) {
                const std::string pair = before + word;
                if (!before.empty() && pair.size() >= 4 && matches_single_or_stretched(pair)) {
                    return true;
                }
            }
        }

        // 5. Check space-stripped compact form against exact/stretched blocked words >= 4 chars
        std::string compact;
        compact.reserve(norm.size());
        for (char c : norm) {
            if (c != ' ') compact.push_back(c);
        }
        if (compact.size() >= 4 && matches_single_or_stretched(compact)) {
            return true;
        }
        return false;
    }

private:
    bool matches_single_or_stretched(const std::string& tok) const {
        if (single_words_.find(tok) != single_words_.end()) {
            return true;
        }
        if (tok.size() >= 4) {
            const std::string collapsed = collapse_runs(tok);
            if (collapsed != tok && collapsed.size() >= 4 && collapsed_words_.find(collapsed) != collapsed_words_.end()) {
                return true;
            }
        }
        return false;
    }

    std::unordered_set<std::string> single_words_;
    std::unordered_set<std::string> collapsed_words_;
    std::vector<std::string> phrases_;
};

} // namespace psynet

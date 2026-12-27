#pragma once

#include "psynet/public_name.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <string>
#include <unordered_set>
#include <vector>

namespace psynet {

class ContentWordFilter {
public:
    static constexpr const char* BUNDLED_NAMES = "nigger\nniggers\nnigga\nniggas\nfaggot\nfaggots\nkike\nchink\nspic\ntranny\nretard\nretarded\nwhite power\nwhite supremacy\nheil hitler\nsieg heil\ngas the jews\nkill all jews\nneo nazi\nkill yourself\nkillyourself\ngo die\nkys\ni will kill you\ni will rape you\nrape\nrapist\ndox you\nswat you\nfuck\nfucker\nfucking\nmotherfucker\nshit\nbullshit\nshithead\nasshole\nbitch\ncunt\ndickhead\ncock\npussy\nblowjob\nporn\npornhub\nhentai\nchild porn\nsend nudes\npsycoopdx staff\npsycoopdx admin\nofficial psycoopdx\npsynet staff\npsynet admin\nofficial psynet\nsteam support\nsend password\nfree steam keys\nnig ger\nn i g g e r\nnigg er\nnigguh\nnig guh\nfag got\nf a g g o t\nfa ggot\nwhite p o w e r\ns i e g heil";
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
        phrases_.clear();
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
                        phrases_.push_back(norm);
                    } else {
                        single_words_.insert(norm);
                    }
                    ++count;
                }
            }
            if (nl == std::string::npos) break;
            pos = nl + 1;
        }
    }

    std::size_t size() const { return single_words_.size() + phrases_.size(); }
    bool empty() const { return single_words_.empty() && phrases_.empty(); }

    static bool is_combining_mark(std::uint32_t cp) {
        return (cp >= 0x0300 && cp <= 0x036f) ||
               (cp >= 0x1ab0 && cp <= 0x1aff) ||
               (cp >= 0x1dc0 && cp <= 0x1dff) ||
               (cp >= 0x20d0 && cp <= 0x20ff) ||
               (cp >= 0xfe20 && cp <= 0xfe2f);
    }

    // Normalizes case, strips combining marks and punctuation into word boundaries, and folds common leetspeak
    // so simple substitutions (e.g. 0->o, 1->i, 3->e, 4->a, @->a, $->s) don't bypass the filter.
    static std::string normalize_text(const std::string& raw) {
        std::string out;
        out.reserve(raw.size());
        bool prev_space = true;
        for (std::size_t pos = 0; pos < raw.size();) {
            std::uint32_t cp = 0;
            if (!read_utf8(raw, pos, cp)) cp = ' ';
            if (is_combining_mark(cp)) continue;
            if (cp >= 0xff01 && cp <= 0xff5e) cp -= 0xfee0;
            char m = cp <= 127 ? static_cast<char>(std::tolower(static_cast<unsigned char>(cp))) : ' ';
            if (m == '@' || m == '4') m = 'a';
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

    // Returns true if candidate text contains a blocked word (whole-token or compact match)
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

        // 2. Check individual tokens (whole-word match avoids false positives like "class" or "Scunthorpe")
        std::size_t pos = 0;
        while (pos < norm.size()) {
            const std::size_t sp = norm.find(' ', pos);
            const std::string tok = (sp == std::string::npos) ? norm.substr(pos) : norm.substr(pos, sp - pos);
            if (!tok.empty() && single_words_.find(tok) != single_words_.end()) {
                return true;
            }
            if (sp == std::string::npos) break;
            pos = sp + 1;
        }

        // 3. Check space-stripped compact form against exact blocked words >= 4 chars
        // (catches obfuscation like "b a d w o r d" or "b_a_d_w_o_r_d")
        std::string compact;
        compact.reserve(norm.size());
        for (char c : norm) {
            if (c != ' ') compact.push_back(c);
        }
        if (compact.size() >= 4 && single_words_.find(compact) != single_words_.end()) {
            return true;
        }
        return false;
    }

private:
    std::unordered_set<std::string> single_words_;
    std::vector<std::string> phrases_;
};

} // namespace psynet

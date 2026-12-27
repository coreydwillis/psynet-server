#pragma once

// Per-address limits and address proofs that use a fixed amount of memory, however many
// addresses send to the server.

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <random>
#include <string>
#include <string_view>
#include <vector>

namespace psynet {

using SteadyTime = std::chrono::steady_clock::time_point;

// SipHash-2-4 with a random key, so nobody outside can work out a token or a table slot.
class KeyedHash {
public:
    KeyedHash() {
        std::random_device random;
        for (auto* key : {&k0_, &k1_}) *key = (std::uint64_t{random()} << 32) | (random() & 0xffffffffu);
    }
    KeyedHash(std::uint64_t k0, std::uint64_t k1) : k0_(k0), k1_(k1) {}

    std::uint64_t operator()(std::string_view text) const {
        std::uint64_t v[4] = {k0_ ^ 0x736f6d6570736575u, k1_ ^ 0x646f72616e646f6du,
                              k0_ ^ 0x6c7967656e657261u, k1_ ^ 0x7465646279746573u};
        std::uint64_t word = 0;
        std::size_t i = 0;
        for (; i < text.size(); ++i) {
            word |= std::uint64_t{static_cast<unsigned char>(text[i])} << (8 * (i % 8));
            if (i % 8 == 7) {
                mix(v, word);
                word = 0;
            }
        }
        mix(v, word | (std::uint64_t{text.size()} << 56));
        v[2] ^= 0xff;
        for (int round = 0; round < 4; ++round) sip_round(v);
        return v[0] ^ v[1] ^ v[2] ^ v[3];
    }

private:
    static std::uint64_t rotl(std::uint64_t x, int bits) { return (x << bits) | (x >> (64 - bits)); }
    static void sip_round(std::uint64_t (&v)[4]) {
        v[0] += v[1]; v[1] = rotl(v[1], 13); v[1] ^= v[0]; v[0] = rotl(v[0], 32);
        v[2] += v[3]; v[3] = rotl(v[3], 16); v[3] ^= v[2];
        v[0] += v[3]; v[3] = rotl(v[3], 21); v[3] ^= v[0];
        v[2] += v[1]; v[1] = rotl(v[1], 17); v[1] ^= v[2]; v[2] = rotl(v[2], 32);
    }
    static void mix(std::uint64_t (&v)[4], std::uint64_t word) {
        v[3] ^= word;
        sip_round(v);
        sip_round(v);
        v[0] ^= word;
    }

    std::uint64_t k0_ = 0, k1_ = 0;
};

// Counts what each address used in the current second, or in a longer time. Addresses are spread over a fixed table by a
// keyed hash, so any number of them can't fill it, slow it down or turn anyone away. Two addresses
// share a count only when they land on the same one of 65,536 places. With `take_over`, the newer
// address starts a fresh count there instead. That suits long periods, where a flood of addresses
// could otherwise use up everyone's count.
class AddressCounts {
public:
    static constexpr std::size_t kSlots = 65536;

    struct Use {
        std::uint32_t period = 0;
        std::uint32_t amount = 0;
        std::uint32_t last = 0; // free for the owner of the table
        std::uint32_t tag = 0;
        bool warned = false;
    };

    explicit AddressCounts(std::chrono::seconds period = std::chrono::seconds(1), bool take_over = false)
        : period_(period), take_over_(take_over) {}

    Use& at(const std::string& ip, SteadyTime now) {
        if (table_.empty()) table_.resize(kSlots);
        const std::uint64_t hash = hash_(ip);
        const auto tag = static_cast<std::uint32_t>(hash >> 32);
        Use& use = table_[hash % kSlots];
        const auto period = static_cast<std::uint32_t>(now.time_since_epoch() / period_) + 1;
        if (use.period != period || (take_over_ && use.tag != tag)) use = {period, 0, 0, tag, false};
        return use;
    }

    void clear() { table_.clear(); }

private:
    std::chrono::seconds period_;
    bool take_over_;
    KeyedHash hash_;
    std::vector<Use> table_;
};

// Tokens that show an address can receive what is sent to it. The server keeps nothing for them, so
// asking for many can't stop others from getting one. A token works for 4 to 8 seconds, and only from
// the address and port it was sent to.
class AddressProof {
public:
    std::string token(const std::string& ip, std::uint16_t port, SteadyTime now) const {
        return make(ip, port, step(now));
    }
    bool check(const std::string& token, const std::string& ip, std::uint16_t port, SteadyTime now) const {
        return token == make(ip, port, step(now)) || token == make(ip, port, step(now) - 1);
    }

private:
    static long long step(SteadyTime now) {
        return std::chrono::duration_cast<std::chrono::seconds>(now.time_since_epoch()).count() / 4;
    }
    // Two numbers, as clients expect. Short, so the answer is hardly larger than the question.
    std::string make(const std::string& ip, std::uint16_t port, long long step) const {
        const std::uint64_t code = hash_(ip + ":" + std::to_string(port) + "@" + std::to_string(step));
        return std::to_string(code % 10) + "-" + std::to_string(code / 10 % 1000000000000000u);
    }

    KeyedHash hash_;
};

} // namespace psynet

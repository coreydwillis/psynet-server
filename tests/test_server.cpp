#include "psynet/http_status.h"
#include "psynet/relay_server.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>
#ifndef _WIN32
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

using namespace psynet;

#define CHECK(cond)                                                                  \
    do {                                                                             \
        if (!(cond)) {                                                               \
            std::cerr << "CHECK FAILED (line " << __LINE__ << "): " #cond "\n";      \
            std::exit(1);                                                            \
        }                                                                            \
    } while (0)

namespace {

const std::string kChallenge = "PSYRELAY1|LIST_CHALLENGE|";

bool has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

struct Peer {
    RelayServer& server;
    UdpTransport socket;
    // A public room of a game with a key is also asked to sign itself. Only the tests of that want to see it.
    inline static bool sees_sign_room = false;

    explicit Peer(RelayServer& s) : server(s) { CHECK(socket.bind(0)); }

    void send(const std::string& text) {
        CHECK(socket.send_to({"127.0.0.1", server.local_port()}, {text.begin(), text.end()}));
    }
    std::string receive() {
        ReceivedDatagram d;
        for (int i = 0; i < 30; ++i) {
            server.poll_once();
            while (socket.poll_receive(d)) {
                const std::string text(d.payload.begin(), d.payload.end());
                if (sees_sign_room || !text.starts_with("PSYRELAY1|SIGN_ROOM|")) return text;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        return {};
    }
    std::string ask(const std::string& text) {
        send(text);
        return receive();
    }
    // Sends a list command, answers the challenge if there is one, and returns rooms by code.
    std::map<std::string, std::string> list(const std::string& command) {
        std::map<std::string, std::string> rooms;
        std::string reply = ask(command);
        if (reply.starts_with(kChallenge)) reply = ask(command + "|" + reply.substr(kChallenge.size()));
        while (reply.starts_with("PSYRELAY1|LOBBY|")) {
            const std::string rest = reply.substr(16);
            rooms[rest.substr(0, rest.find('|'))] = reply;
            reply = receive();
        }
        CHECK(reply == "PSYRELAY1|LIST_END|" + std::to_string(rooms.size()));
        return rooms;
    }
};

std::string register3(const std::string& code, const std::string& game, const std::string& version,
                      const std::string& is_public = "1") {
    return "PSYRELAY1|REGISTER3|" + code + "|1|8|coop|CAMA|Jack|" + is_public + "|0|My room|" + game + "|" + version;
}
std::string register3(const std::string& code, const std::string& game) {
    const KnownGame* known = find_known_game(game);
    return register3(code, game, std::to_string(known ? known->current_protocol_version : 13));
}
std::string registered(const std::string& code) { return "PSYRELAY1|REGISTERED|" + code + "|127.0.0.1|"; }

std::string send_join(Peer& peer, const std::string& q) {
    const std::string ch = peer.ask(q);
    CHECK(ch.starts_with(kChallenge));
    const std::string with_token = q + ch.substr(kChallenge.size());
    peer.send(with_token);
    return with_token;
}

void set_games(RelayServer& server, const std::string& games) {
    std::string error;
    CHECK(server.set_games(games, error));
}

void test_games_setting() {
    std::vector<GameRule> games;
    std::string error;
    CHECK(parse_games("psychonauts, dcote:32", games, error));
    CHECK(games.size() == 2 && games[0].max_rooms == 0 && games[1].id == "dcote" && games[1].max_rooms == 32);
    CHECK(parse_games("psychonauts dcote", games, error) && games.size() == 2);
    for (const char* bad : {"", " , ", "DCotE", "dcote:", "dcote:0", "dcote:1025", "dcote:-1", "dcote:4x", "dcote: 4",
                            "dcote,dcote", "a|b", "*", "a-name-that-is-too-long"}) {
        error.clear();
        CHECK(!parse_games(bad, games, error));
        CHECK(!error.empty() && games.size() == 2); // a mistake leaves the old list alone
    }

    RelayServer server;
    CHECK(server.serves("psychonauts") && !server.serves("dcote"));
    server.set_max_rooms(100);
    set_games(server, "psychonauts, dcote:32");
    CHECK(server.room_limit("psychonauts") == 50 && server.room_limit("dcote") == 32 && server.room_limit("other") == 0);
    set_games(server, "dcote");
    CHECK(server.room_limit("dcote") == 100);
}

void test_rooms_stay_in_their_game() {
    RelayServer server;
    set_games(server, "psychonauts, dcote");
    CHECK(server.start(0));
    Peer camp_host(server), psy_host(server), dcote_host(server), hidden_host(server), browser(server);
    CHECK(camp_host.ask(register3("CAMP-1", "psychonauts")).starts_with(registered("CAMP-1")));
    CHECK(psy_host.ask(register3("CAMP-2", "psychonauts", "13")).starts_with(registered("CAMP-2")));
    CHECK(dcote_host.ask(register3("INNS-1", "dcote", "12")).starts_with(registered("INNS-1")));
    CHECK(hidden_host.ask(register3("INNS-2", "dcote", "12", "0")).starts_with(registered("INNS-2")));

    auto rooms = browser.list("PSYRELAY1|LIST3|psychonauts");
    CHECK(rooms.size() == 2 && rooms["CAMP-1"].ends_with("|My room|13") && rooms["CAMP-2"].ends_with("|13"));
    rooms = browser.list("PSYRELAY1|LIST3|dcote");
    CHECK(rooms.size() == 1);
    CHECK(rooms["INNS-1"] == "PSYRELAY1|LOBBY|INNS-1|0.0.0.0|27777|1|8|coop|CAMA|Jack|0|My room|12");

    CHECK(browser.ask("PSYRELAY1|PING|psychonauts") == "PSYRELAY1|PONG|2|2");
    CHECK(browser.ask("PSYRELAY1|PING|dcote") == "PSYRELAY1|PONG|1|2");
    const std::string challenge = browser.ask("PSYRELAY1|GAMES");
    CHECK(challenge.starts_with(kChallenge));
    CHECK(browser.ask("PSYRELAY1|GAMES|" + challenge.substr(kChallenge.size())) ==
          "PSYRELAY1|GAMES|psychonauts:2:2:128|dcote:1:2:128");

    // Codes are shared by every game, and a room can't change game.
    CHECK(browser.ask(register3("CAMP-1", "dcote")) == "PSYRELAY1|TAKEN|CAMP-1");
    CHECK(dcote_host.ask(register3("INNS-1", "psychonauts")) == "PSYRELAY1|TAKEN|INNS-1");
    CHECK(camp_host.ask(register3("CAMP-1", "psychonauts")).starts_with(registered("CAMP-1")));

    const std::string json = server.build_status_json();
    CHECK(has(json, "\"game\": \"dcote\", \"version\": 12"));
    CHECK(has(json, "{\"id\": \"dcote\", \"name\": \"Call of Cthulhu: Dark Corners of the Earth\", \"public_rooms\": 1, \"total_rooms\": 2, \"max_rooms\": 128, \"official_only\": false}"));
    CHECK(!has(json, "INNS-2"));
    CHECK(find_known_game("psychonauts") != nullptr && game_display_name("psychonauts") == "Psychonauts");
    CHECK(find_known_game("dcote") != nullptr && find_known_game("custom_game") == nullptr);
    CHECK(game_display_name("custom_game") == "custom_game");
}

// Every game in the registry, so a new one is covered as soon as it's added there.
void test_known_games() {
    std::string everything;
    for (const auto& game : kKnownGames) {
        CHECK(is_valid_game_id(game.id) && !game.display_name.empty() && game.project_url.starts_with("https://"));
        CHECK(game.min_protocol_version >= 1 && game.min_protocol_version <= game.current_protocol_version);
        CHECK(find_known_game(game.id) == &game); // no ID is there twice
        everything += (everything.empty() ? "" : ",") + std::string(game.id);
    }
    RelayServer all;
    set_games(all, everything);
    CHECK(all.start(0));
    std::vector<std::unique_ptr<Peer>> hosts;
    for (const auto& game : kKnownGames) {
        const std::string id(game.id);
        hosts.push_back(std::make_unique<Peer>(all));
        CHECK(hosts.back()->ask(register3("ROOM-" + id, id)).starts_with(registered("ROOM-" + id)));

        RelayServer others;
        set_games(others, "another-game");
        CHECK(others.start(0));
        Peer refused(others);
        CHECK(refused.ask(register3("ROOM-" + id, id)) == "PSYRELAY1|UNSUPPORTED_GAME|" + id);
        CHECK(refused.ask("PSYRELAY1|LIST3|" + id) == "PSYRELAY1|UNSUPPORTED_GAME|" + id);
    }
    Peer browser(all);
    for (const auto& game : kKnownGames) {
        const std::string id(game.id);
        const auto rooms = browser.list("PSYRELAY1|LIST3|" + id);
        CHECK(rooms.size() == 1 && rooms.contains("ROOM-" + id)); // its own, and no other game's
    }
}

SigningKey test_key(std::uint8_t first) { // made up, and only for these tests
    SigningKey key{};
    for (std::size_t i = 0; i < key.size(); ++i) key[i] = static_cast<std::uint8_t>(first + i * 7);
    return key;
}
std::string hex(const PublicKey& key) {
    std::string out;
    for (const std::uint8_t b : key) {
        out.push_back("0123456789abcdef"[b >> 4]);
        out.push_back("0123456789abcdef"[b & 15]);
    }
    return out;
}

void test_signatures() {
    // The first test of RFC 8032, 7.1
    const std::string rfc = "9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60";
    const auto signer = read_release_key("12:" + rfc);
    CHECK(signer && signer->number == 12);
    for (const std::string& bad : {std::string(), rfc, ":" + rfc, "0:" + rfc, "70000:" + rfc, "-1:" + rfc, "1:" + rfc + "0", "1:" + rfc.substr(1), std::string("1:"), std::string("1")}) {
        CHECK(!read_release_key(bad));
    }
    CHECK(hex(public_key_of(signer->key)) == "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a");

    const SigningKey key = test_key(1);
    const PublicKey open = public_key_of(key);
    const std::string signature = sign_room(key, "dcote", 3, "INNS-1", "12-34");
    CHECK(signature.size() == 128 && check_room_signature(open, "dcote", 3, "INNS-1", "12-34", signature));
    CHECK(!check_room_signature(open, "psychonauts", 3, "INNS-1", "12-34", signature));
    CHECK(!check_room_signature(open, "dcote", 4, "INNS-1", "12-34", signature));
    CHECK(!check_room_signature(open, "dcote", 3, "INNS-2", "12-34", signature));
    CHECK(!check_room_signature(open, "dcote", 3, "INNS-1", "12-35", signature));
    CHECK(!check_room_signature(public_key_of(test_key(2)), "dcote", 3, "INNS-1", "12-34", signature));
    for (const std::string& bad : {std::string(), signature.substr(1), signature + "0", std::string(128, 'g'), std::string(128, '0')}) {
        CHECK(!check_room_signature(open, "dcote", 3, "INNS-1", "12-34", bad));
    }
    for (const char* bad : {"", "d75a", "D75A980182B10AB7D54BFED3C964073A0EE172F3DAA62325AF021A68F707511A"}) CHECK(!read_public_key(bad));

    for (const GameKey& k : kGameKeys) {
        CHECK(find_known_game(k.game) && k.number >= 1 && k.number <= kMaxKeyNumber && read_public_key(k.public_key));
        CHECK(std::count_if(kGameKeys.begin(), kGameKeys.end(), [&](const GameKey& o) { return o.game == k.game && o.number == k.number; }) == 1);
    }
}

void test_key_settings() {
    RelayServer server;
    set_games(server, "mygame, dcote");
    const std::string key = hex(public_key_of(test_key(1)));
    std::string error;
    CHECK(server.set_keys("", error) && server.set_official_only("", error));
    CHECK(!server.set_official_only("mygame", error) && has(error, "no key"));
    for (const std::string& bad : {std::string("mygame"), std::string("mygame:1"), std::string("mygame:1:abc"), "mygame:0:" + key, "mygame:70000:" + key, "mygame:x:" + key,
                                   "other:1:" + key, "mygame:1:" + key + ",mygame:1:" + key}) {
        error.clear();
        CHECK(!server.set_keys(bad, error) && !error.empty() && !server.has_keys("mygame"));
    }
    CHECK(server.set_keys("mygame:1:" + key + ", mygame:2:" + hex(public_key_of(test_key(2))), error));
    CHECK(server.set_official_only("mygame", error) && server.official_only("mygame") && !server.official_only("dcote"));
    CHECK(!server.set_official_only("dcote", error) && !server.set_official_only("other", error));
    CHECK(server.official_only("mygame")); // a mistake leaves the old list alone
}

// Registers a room and signs it the way a game does. Returns the server's last answer.
std::string host_signed(Peer& host, const std::string& code, const SigningKey& key, unsigned number, const std::string& game = "mygame") {
    CHECK(host.ask(register3(code, game)).starts_with(registered(code)));
    const std::string prefix = "PSYRELAY1|SIGN_ROOM|" + code + "|";
    const std::string asked = host.receive();
    CHECK(asked.starts_with(prefix));
    const std::string token = asked.substr(prefix.size(), asked.rfind('|') - prefix.size());
    return host.ask("PSYRELAY1|SIGNATURE|" + code + "|" + std::to_string(number) + "|" + token + "|" +
                    sign_room(key, game, number, code, token));
}

void test_official_rooms() {
    const SigningKey old_key = test_key(1), new_key = test_key(2);
    Peer::sees_sign_room = true;
    const std::string keys = "mygame:1:" + hex(public_key_of(old_key)) + ",mygame:2:" + hex(public_key_of(new_key));
    std::string error;
    const auto set_up = [&](RelayServer& server, bool required) {
        set_games(server, "mygame, dcote");
        server.set_control_rate_limit(1000); // everyone here has the same address
        server.set_code_guess_limit(1000);
        CHECK(server.set_keys(keys, error) && server.set_official_only(required ? "mygame" : "", error) && server.start(0));
    };
    const std::string list = "PSYRELAY1|LIST3|mygame";

    // Off, as it is unless the owner turns it on: every room is listed, and the ones that signed are counted.
    {
        RelayServer server;
        set_up(server, false);
        Peer release(server), copy(server), other(server), browser(server);
        CHECK(host_signed(release, "GOOD-1", old_key, 1) == "PSYRELAY1|SIGNED|GOOD-1");
        CHECK(copy.ask(register3("COPY-1", "mygame")).starts_with(registered("COPY-1")));
        CHECK(copy.receive().ends_with("|0")); // asked, but it isn't needed
        CHECK(browser.list(list).size() == 2 && server.official_room_count() == 1);
        CHECK(has(server.build_status_json(), "\"official\": true") && has(server.build_status_json(), "\"official_only\": false"));
        CHECK(has(server.build_prometheus_metrics(), "psynet_rooms_official{game=\"mygame\"} 1\n"));
        // A game without a key never hears about any of this.
        CHECK(other.ask(register3("INNS-1", "dcote", "12")).starts_with(registered("INNS-1")));
        CHECK(other.receive().empty());
        CHECK(browser.list("PSYRELAY1|LIST3|dcote").size() == 1);
    }

    RelayServer server;
    set_up(server, true);
    Peer release(server), newer(server), copy(server), hidden(server), other(server), browser(server);
    CHECK(host_signed(release, "GOOD-1", old_key, 1) == "PSYRELAY1|SIGNED|GOOD-1");
    CHECK(host_signed(newer, "GOOD-2", new_key, 2) == "PSYRELAY1|SIGNED|GOOD-2"); // both keys work during a change
    CHECK(other.ask(register3("INNS-1", "dcote", "12")).starts_with(registered("INNS-1")) && other.receive().empty());
    CHECK(browser.list(list).size() == 2 && browser.list("PSYRELAY1|LIST3|dcote").size() == 1);
    // It stays official while it's open, and isn't asked again.
    CHECK(release.ask(register3("GOOD-1", "mygame")).starts_with(registered("GOOD-1")) && release.receive().empty());
    CHECK(browser.list(list).size() == 2);

    // Without a key: the room opens and can be found by its code, but isn't listed. The host is told on every registration.
    CHECK(copy.ask(register3("COPY-1", "mygame")).starts_with(registered("COPY-1")));
    const std::string asked = copy.receive();
    CHECK(asked.starts_with("PSYRELAY1|SIGN_ROOM|COPY-1|") && asked.ends_with("|1"));
    CHECK(copy.ask(register3("COPY-1", "mygame")).starts_with(registered("COPY-1")) && has(copy.receive(), "SIGN_ROOM"));
    CHECK(browser.list(list).size() == 2);
    const std::string lookup = "PSYRELAY1|LOOKUP3|mygame|COPY-1";
    const std::string challenge = browser.ask(lookup);
    CHECK(browser.ask(lookup + "|" + challenge.substr(kChallenge.size())).starts_with("PSYRELAY1|ROOM|COPY-1|mygame|"));
    // A room that isn't meant for the list has nothing to prove.
    CHECK(hidden.ask(register3("HIDE-1", "mygame", "7", "0")).starts_with(registered("HIDE-1")) && hidden.receive().empty());

    // Wrong signatures
    const std::string token = asked.substr(27, asked.rfind('|') - 27);
    const auto sign = [&](Peer& peer, const std::string& code, unsigned number, const std::string& with, const std::string& signature) {
        return peer.ask("PSYRELAY1|SIGNATURE|" + code + "|" + std::to_string(number) + "|" + with + "|" + signature);
    };
    const std::string refused = "PSYRELAY1|BAD_SIGNATURE|COPY-1";
    CHECK(sign(copy, "COPY-1", 1, token, sign_room(new_key, "mygame", 1, "COPY-1", token)) == refused); // another key
    CHECK(sign(copy, "COPY-1", 3, token, sign_room(old_key, "mygame", 3, "COPY-1", token)) == refused); // a number nobody has
    CHECK(sign(copy, "COPY-1", 1, token, sign_room(old_key, "mygame", 1, "GOOD-1", token)) == refused); // another room's
    CHECK(sign(copy, "COPY-1", 1, "12-34", sign_room(old_key, "mygame", 1, "COPY-1", "12-34")) == refused); // a token that isn't ours
    CHECK(sign(copy, "COPY-1", 1, token, std::string(128, '0')) == refused);
    // Someone else's address can't use the token, or sign another host's room
    Peer thief(server);
    CHECK(thief.ask(register3("THIEF-1", "mygame")).starts_with(registered("THIEF-1")) && has(thief.receive(), "SIGN_ROOM"));
    CHECK(sign(thief, "THIEF-1", 1, token, sign_room(old_key, "mygame", 1, "THIEF-1", token)) == "PSYRELAY1|BAD_SIGNATURE|THIEF-1");
    CHECK(sign(thief, "COPY-1", 1, token, sign_room(old_key, "mygame", 1, "COPY-1", token)).empty());
    CHECK(browser.list(list).size() == 2);
    // The real thing still works after all that
    CHECK(sign(copy, "COPY-1", 1, token, sign_room(old_key, "mygame", 1, "COPY-1", token)) == "PSYRELAY1|SIGNED|COPY-1");
    CHECK(browser.list(list).size() == 3);

    // The host leaves and a player with a copy takes over the code: the room goes on, off the list.
    release.send("PSYRELAY1|UNREGISTER|GOOD-1");
    CHECK(hidden.ask(register3("GOOD-1", "mygame")).starts_with(registered("GOOD-1")) && has(hidden.receive(), "SIGN_ROOM"));
    auto rooms = browser.list(list);
    CHECK(rooms.size() == 2 && !rooms.contains("GOOD-1"));
    // Then one with a release takes over from there
    hidden.send("PSYRELAY1|UNREGISTER|GOOD-1");
    CHECK(host_signed(release, "GOOD-1", old_key, 1) == "PSYRELAY1|SIGNED|GOOD-1" && browser.list(list).contains("GOOD-1"));

    // After a restart the server asks again, and the same host is back in the list
    const std::uint16_t port = server.local_port();
    server.stop();
    CHECK(server.start(port) && browser.list(list).empty());
    CHECK(host_signed(release, "GOOD-1", old_key, 1) == "PSYRELAY1|SIGNED|GOOD-1" && browser.list(list).size() == 1);

    // The old key is gone: a release that has it still hosts, off the list
    RelayServer later;
    set_games(later, "mygame");
    CHECK(later.set_keys("mygame:2:" + hex(public_key_of(new_key)), error) && later.set_official_only("mygame", error) && later.start(0));
    Peer old_release(later), looking(later);
    CHECK(host_signed(old_release, "OLD-1", old_key, 1) == "PSYRELAY1|BAD_SIGNATURE|OLD-1");
    CHECK(looking.list(list).empty() && later.active_room_count() == 1);

    // A server with only private rooms doesn't ask
    RelayServer quiet;
    set_up(quiet, true);
    quiet.set_private_only(true);
    Peer invited(quiet);
    CHECK(invited.ask(register3("GOOD-1", "mygame")).starts_with(registered("GOOD-1")) && invited.receive().empty());

    // The registry's own keys: a server that sets nothing asks for a signature, and still lists everyone.
    for (const GameKey& k : kGameKeys) {
        const std::string game(k.game);
        RelayServer plain;
        set_games(plain, game);
        CHECK(plain.has_keys(game) && !plain.official_only(game) && plain.start(0));
        Peer host(plain), looker(plain);
        CHECK(host.ask(register3("CAMP-1", game)).starts_with(registered("CAMP-1")));
        CHECK(host.receive().ends_with("|0") && looker.list("PSYRELAY1|LIST3|" + game).size() == 1);
    }
    Peer::sees_sign_room = false;
}

void test_server_for_one_game() {
    RelayServer server;
    set_games(server, "dcote");
    CHECK(server.start(0));
    Peer peer(server);
    CHECK(peer.ask(register3("CAMP-1", "psychonauts")) == "PSYRELAY1|UNSUPPORTED_GAME|psychonauts");
    CHECK(peer.ask("PSYRELAY1|LIST3|psychonauts") == "PSYRELAY1|UNSUPPORTED_GAME|psychonauts");
    CHECK(peer.ask("PSYRELAY1|PING|psychonauts") == "PSYRELAY1|UNSUPPORTED_GAME|psychonauts");
    CHECK(peer.ask("PSYRELAY1|PING|dcote") == "PSYRELAY1|PONG|0|0");
    CHECK(server.active_room_count() == 0);
    CHECK(peer.ask(register3("INNS-1", "dcote", "12")).starts_with(registered("INNS-1")));
}

// Limits and proofs keep working however many addresses send at once.
void test_address_limits() {
    // From the SipHash paper: key 00..0f, message 00..0e
    std::string message;
    for (char c = 0; c < 15; ++c) message.push_back(c);
    CHECK(KeyedHash(0x0706050403020100u, 0x0f0e0d0c0b0a0908u)(message) == 0xa129ca6149be45e5u);
    CHECK(KeyedHash()("a") != KeyedHash()("a")); // every server has its own key

    const auto now = std::chrono::steady_clock::now();
    AddressCounts counts;
    counts.at("192.0.2.1", now).amount = 40;
    std::size_t crowded = 0;
    for (int i = 0; i < 100000; ++i) {
        const std::string ip = "10." + std::to_string(i >> 16) + "." + std::to_string(i >> 8 & 255) + "." + std::to_string(i & 255);
        if (++counts.at(ip, now).amount > 40) ++crowded;
    }
    CHECK(crowded < 50); // only those that share a place with the busy address
    CHECK(counts.at("192.0.2.1", now).amount >= 40);
    CHECK(counts.at("192.0.2.1", now + std::chrono::seconds(1)).amount == 0);

    // A long count goes to the newest address on a place, so a flood can't use up everyone's.
    AddressCounts codes(std::chrono::seconds(60), true);
    for (int i = 0; i < 300000; ++i) ++codes.at("10." + std::to_string(i >> 16) + "." + std::to_string(i), now).amount;
    CHECK(codes.at("192.0.2.1", now).amount == 0);
    codes.at("192.0.2.1", now).amount = 7;
    CHECK(codes.at("192.0.2.1", now).amount == 7);

    const AddressProof proof;
    const std::string token = proof.token("192.0.2.1", 5000, now);
    CHECK(token.size() <= 20 && token[1] == '-');
    CHECK(proof.check(token, "192.0.2.1", 5000, now) && proof.check(token, "192.0.2.1", 5000, now + std::chrono::seconds(4)));
    CHECK(!proof.check(token, "192.0.2.1", 5001, now) && !proof.check(token, "192.0.2.2", 5000, now));
    CHECK(!proof.check(token, "192.0.2.1", 5000, now + std::chrono::seconds(8)));
    CHECK(!AddressProof().check(token, "192.0.2.1", 5000, now)); // another server's token
}

void test_room_limits() {
    RelayServer server;
    server.set_max_rooms(4);
    set_games(server, "psychonauts, dcote:1");
    CHECK(server.start(0));
    Peer peer(server);
    CHECK(peer.ask(register3("D-1", "dcote")).starts_with(registered("D-1")));
    CHECK(peer.ask(register3("D-2", "dcote")) == "PSYRELAY1|FULL");
    CHECK(peer.ask(register3("D-1", "dcote")).starts_with(registered("D-1"))); // a full game still refreshes
    CHECK(peer.ask(register3("P-1", "psychonauts")).starts_with(registered("P-1")));
    CHECK(peer.ask(register3("P-2", "psychonauts")).starts_with(registered("P-2")));
    CHECK(peer.ask(register3("P-3", "psychonauts")) == "PSYRELAY1|FULL");
}

void test_bad_input() {
    RelayServer server;
    set_games(server, "psychonauts, dcote");
    CHECK(server.start(0));
    Peer peer(server), other(server);
    for (const char* version : {"", "0", "-1", "1x", "4294967296"})
        CHECK(peer.ask(register3("R-1", "dcote", version)) == "PSYRELAY1|INVALID_ROOM|R-1");
    CHECK(peer.ask(register3("R-1", "DCotE")) == "PSYRELAY1|INVALID_ROOM|R-1");
    CHECK(peer.ask(register3("R-1", "")) == "PSYRELAY1|INVALID_ROOM|R-1");
    CHECK(peer.ask(register3("R-1", "dcote") + "|extra") == "PSYRELAY1|INVALID_NAME|R-1");
    CHECK(peer.ask("PSYRELAY1|REGISTER3|R-1|9|8|coop|A|Jack|1|0|Room|dcote|1") == "PSYRELAY1|INVALID_ROOM|R-1");
    CHECK(peer.ask("PSYRELAY1|REGISTER3|R-1|1|8|coop|A|Jack|1|0|steam support|dcote|12") == "PSYRELAY1|BLOCKED_NAME|R-1");
    CHECK(peer.ask("PSYRELAY1|REGISTER3|R-1|1|8|steam_support|A|Jack|1|0|Room|dcote|12") == "PSYRELAY1|BLOCKED_NAME|R-1");
    CHECK(peer.ask("PSYRELAY1|REGISTER3|R-1|1|8|coop|steam-support|Jack|1|0|Room|dcote|12") == "PSYRELAY1|BLOCKED_NAME|R-1");
    // Commands from before rooms had a game are gone, so old clients get no answer.
    for (const char* ignored : {"PSYRELAY1|REGISTER|R-1|1|16|coop|CAMA|Raz", "PSYRELAY1|LIST", "PSYRELAY1|LIST2",
                                "PSYRELAY1|REGISTER2|R-1|1|16|coop|CAMA|Raz|1|0|My camp", "PSYRELAY1|JOIN|R-1",
                                "PSYRELAY1|PING", "PSYR\x03R-1hello", "PSYRELAY1|LIST3", "PSYRELAY1|LIST3|", "PSYRELAY1|LIST3|../x", "PSYRELAY1|PING|<b>",
                                "PSYRELAY1|LIST3|dcote|1-1", "PSYRELAY1|LIST3|dcote|1-1|2"})
        CHECK(peer.ask(ignored).empty());
    CHECK(server.active_room_count() == 0);

    // A list is always challenged, and a token works only for its own socket.
    const std::string challenge = peer.ask("PSYRELAY1|LIST3|dcote");
    CHECK(challenge.starts_with(kChallenge));
    const std::string answer = "PSYRELAY1|LIST3|dcote|" + challenge.substr(kChallenge.size());
    CHECK(other.ask(answer).empty());
    CHECK(peer.ask("PSYRELAY1|LIST3|dcote|1-1").empty());
    CHECK(peer.ask(answer) == "PSYRELAY1|LIST_END|0");
}

void test_ownership_bans_and_rate() {
    RelayServer server;
    CHECK(server.start(0));
    Peer owner(server), attacker(server);
    CHECK(owner.ask(register3("SAFE", "psychonauts")).starts_with(registered("SAFE")));
    CHECK(attacker.ask(register3("SAFE", "psychonauts")) == "PSYRELAY1|TAKEN|SAFE");
    attacker.send("PSYRELAY1|UNREGISTER|SAFE");
    CHECK(attacker.receive().empty() && server.active_room_count() == 1);
    server.load_ip_banlist_text("# notes\n127.0.0.1 # spam\n");
    CHECK(attacker.ask("PSYRELAY1|PING|psychonauts").empty());
    server.load_ip_banlist_text("198.51.100.0/24\n127.0.0.99/8 # range\n1.2.3\n1.2.3.256\n10.0.0.0/33\n010.0.0.0/8\n0.0.0.0/0\n::1\nhost\n\n# note\n");
    CHECK(server.banned_ip_count() == 2 && server.skipped_ban_count() == 7);
    CHECK(attacker.ask("PSYRELAY1|PING|psychonauts").empty());
    std::string many;
    for (int i = 0; i < 1005; ++i) many += "10." + std::to_string(i / 256) + "." + std::to_string(i % 256) + ".0/24\n";
    RelayServer full;
    full.load_ip_banlist_text(many);
    CHECK(full.banned_ip_count() == RelayServer::kMaxBannedRanges && full.skipped_ban_count() == 5);
    server.unban_ip(" 127.0.0.0/8 ");
    CHECK(attacker.ask("PSYRELAY1|PING|psychonauts") == "PSYRELAY1|PONG|0|0");
    server.load_ip_banlist_text("");
    SteadyTime now = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    server.set_limit_clock([&] { return now; });
    server.set_control_rate_limit(3);
    bool limited = false;
    for (int i = 0; i < 6; ++i) limited |= attacker.ask("PSYRELAY1|PING|psychonauts") == "PSYRELAY1|RATE_LIMIT";
    CHECK(limited);
    now += std::chrono::seconds(1);
    CHECK(attacker.ask("PSYRELAY1|PING|psychonauts") == "PSYRELAY1|PONG|0|0");
}

// The relay forwards one room's frames to its own host and player, whatever the game.
void test_relay_routes() {
    RelayServer server;
    set_games(server, "psychonauts, dcote");
    CHECK(server.start(0));
    Peer psy_host(server), dcote_host(server), player(server), stranger(server);
    CHECK(psy_host.ask(register3("CAMP-1", "psychonauts")).starts_with(registered("CAMP-1")));
    CHECK(dcote_host.ask(register3("INNS-1", "dcote", "12")).starts_with(registered("INNS-1")));
    const std::string head = std::string("\x06") + "INNS-1";
    const std::string route = head + std::string(16, 'i');
    send_join(player, "PSY2Q" + route);
    const std::string asked = dcote_host.receive();
    // The host sees the server's own ID for this player, and the player keeps theirs.
    CHECK(asked.size() == 28 && asked.starts_with("PSY2Q" + head) && asked != "PSY2Q" + route);
    const std::string host_route = asked.substr(5);
    CHECK(psy_host.receive().empty());
    // Only a host that answers gets anything more.
    player.send("PSY2D" + route + "early");
    dcote_host.send("PSY2K" + route + "guessed");
    CHECK(dcote_host.receive().empty() && player.receive().empty());
    dcote_host.send("PSY2K" + host_route + "key");
    CHECK(player.receive() == "PSY2K" + route + "key");
    player.send("PSY2R" + route + "answer");
    CHECK(dcote_host.receive() == "PSY2R" + host_route + "answer");
    dcote_host.send("PSY2D" + host_route + "secret");
    CHECK(player.receive() == "PSY2D" + route + "secret");
    psy_host.send("PSY2D" + host_route + "wrong");
    stranger.send("PSY2D" + route + "wrong");
    CHECK(player.receive().empty() && dcote_host.receive().empty());
}

// One address can't take all of a room's join slots, and a room's relayed bytes are capped.
void test_relay_limits() {
    RelayServer server;
    server.set_relay_room_bytes_per_sec(4096);
    CHECK(server.start(0));
    Peer host(server), flooder(server);
    CHECK(host.ask(register3("CAMP-9", "psychonauts")).starts_with(registered("CAMP-9")));
    int opened = 0;
    std::string first; // the ID the host sees for the first player
    const std::string ch = flooder.ask("PSYRELAY1|PROVE");
    CHECK(ch.starts_with(kChallenge));
    const std::string token = ch.substr(kChallenge.size());
    const auto open_route = [&](char c) { flooder.send("PSY2Q" + std::string("\x06") + "CAMP-9" + std::string(16, c) + token); };
    for (char c = 'a'; c < 'a' + 10; ++c) {
        open_route(c);
        const std::string asked = host.receive();
        if (!asked.empty()) {
            ++opened;
            if (c == 'a') first = asked.substr(5);
        } else CHECK(flooder.receive() == "PSYRELAY1|ROOM_BUSY|CAMP-9");
    }
    CHECK(opened == static_cast<int>(RelayServer::kMaxRoutesPerIpPerRoom));

    // A player who has gone quiet makes room for the next one, and the others keep their place.
    server.set_route_quiet_time(std::chrono::milliseconds(150));
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    for (char c = 'a'; c < 'a' + 7; ++c) {
        open_route(c);
        CHECK(!host.receive().empty());
    }
    open_route('z');
    CHECK(!host.receive().empty());
    server.set_route_quiet_time(std::chrono::minutes(1)); // however slow this computer is
    open_route('y');
    CHECK(host.receive().empty() && flooder.receive() == "PSYRELAY1|ROOM_BUSY|CAMP-9");
    open_route('h'); // the quiet one lost its place
    CHECK(host.receive().empty() && flooder.receive() == "PSYRELAY1|ROOM_BUSY|CAMP-9");

    const std::string payload(1000, 'x');
    int delivered = 0;
    for (int i = 0; i < 8; ++i) {
        host.send("PSY2D" + first + payload);
        if (!flooder.receive().empty()) ++delivered;
    }
    CHECK(delivered >= 2 && delivered < 8);
}

// Joins that never finish give way to new ones, and players who joined keep their place.
void test_unfinished_joins() {
    RelayServer server;
    server.set_control_rate_limit(100000);
    CHECK(server.start(0));
    Peer host(server), player(server);
    CHECK(host.ask(register3("CAMP-9", "psychonauts")).starts_with(registered("CAMP-9")));
    const std::string head = std::string("\x06") + "CAMP-9";
    const std::string mine = head + std::string(16, 'p');
    send_join(player, "PSY2Q" + mine);
    const std::string seen = host.receive().substr(5);
    host.send("PSY2K" + seen + "key");
    CHECK(!player.receive().empty());
    player.send("PSY2R" + mine + "answer");
    CHECK(host.receive() == "PSY2R" + seen + "answer");
    host.send("PSY2D" + seen + "welcome");
    CHECK(player.receive() == "PSY2D" + mine + "welcome");

#ifdef __linux__
    // Linux can send from any address in 127.0.0.0/8, so these come from 100 different ones.
    for (int i = 0; i < 100; ++i) {
        const int s = ::socket(AF_INET, SOCK_DGRAM, 0);
        timeval tv{};
        tv.tv_usec = 200000;
        ::setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        sockaddr_in from{}, to{};
        from.sin_family = to.sin_family = AF_INET;
        from.sin_addr.s_addr = htonl(0x7f010001u + static_cast<unsigned>(i));
        to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        to.sin_port = htons(server.local_port());
        CHECK(::bind(s, reinterpret_cast<sockaddr*>(&from), sizeof from) == 0);
        const std::string ask = "PSY2Q" + head + std::string(15, 'q') + static_cast<char>(i);
        CHECK(::sendto(s, ask.data(), ask.size(), 0, reinterpret_cast<sockaddr*>(&to), sizeof to) > 0);
        char buf[256];
        ssize_t n = -1;
        for (int p = 0; p < 50 && n <= 0; ++p) {
            server.poll_once();
            n = ::recvfrom(s, buf, sizeof buf, 0, nullptr, nullptr);
        }
        CHECK(n > 0);
        const std::string ch(buf, static_cast<std::size_t>(n));
        CHECK(ch.starts_with(kChallenge));
        const std::string proven_ask = ask + ch.substr(kChallenge.size());
        CHECK(::sendto(s, proven_ask.data(), proven_ask.size(), 0, reinterpret_cast<sockaddr*>(&to), sizeof to) > 0);
        ::close(s);
        CHECK(!host.receive().empty()); // every one of them gets a place
    }
#endif
    player.send("PSY2D" + mine + "still here");
    CHECK(host.receive() == "PSY2D" + seen + "still here");
}

// Some places are kept for hosts that proved their address, and hosts that didn't give way to them.
void test_proven_hosts() {
    RelayServer server;
    server.set_max_rooms(4);
    CHECK(server.start(0));
    Peer peer(server), host(server), other(server);
    for (const char* code : {"A-1", "A-2", "A-3"}) CHECK(peer.ask(register3(code, "psychonauts")).starts_with(registered(code)));
    CHECK(peer.ask(register3("A-4", "psychonauts")) == "PSYRELAY1|FULL");

    const auto prove = [&](Peer& p) {
        const std::string reply = p.ask("PSYRELAY1|PROVE");
        CHECK(reply.starts_with(kChallenge));
        return reply.substr(kChallenge.size());
    };
    const std::string token = prove(host);
    CHECK(other.ask(register3("B-1", "psychonauts") + "|" + token) == "PSYRELAY1|INVALID_NAME|B-1"); // someone else's
    CHECK(host.ask(register3("B-1", "psychonauts") + "|" + token).starts_with(registered("B-1")));
    CHECK(host.ask(register3("B-1", "psychonauts")).starts_with(registered("B-1"))); // still proven without it
    CHECK(server.active_room_count() == 4);
    CHECK(host.ask(register3("B-2", "psychonauts") + "|" + token).starts_with(registered("B-2")));
    CHECK(server.active_room_count() == 4); // an unproven one made place
    for (const char* code : {"B-3", "B-4"}) CHECK(host.ask(register3(code, "psychonauts") + "|" + token).starts_with(registered(code)));
    CHECK(host.ask(register3("B-5", "psychonauts") + "|" + token) == "PSYRELAY1|FULL"); // proven ones never do
}

// After many different codes, an address learns nothing about unlisted rooms, and can still join listed ones.
void test_code_guesses() {
    RelayServer server;
    SteadyTime now{std::chrono::seconds(120)};
    server.set_limit_clock([&] { return now; });
    server.set_code_guess_limit(5);
    CHECK(server.start(0));
    Peer host(server), player(server);
    CHECK(host.ask(register3("OPEN", "psychonauts")).starts_with(registered("OPEN")));
    CHECK(host.ask(register3("QUIET", "psychonauts", "13", "0")).starts_with(registered("QUIET")));
    const std::string ch = player.ask("PSYRELAY1|PROVE");
    CHECK(ch.starts_with(kChallenge));
    const std::string token = ch.substr(kChallenge.size());
    char id = 'a';
    const auto join = [&](const std::string& code) {
        player.send("PSY2Q" + std::string(1, static_cast<char>(code.size())) + code + std::string(16, id++) + token);
        return player.receive();
    };
    for (int i = 0; i < 9; ++i) CHECK(join("NONE-1") == "PSYRELAY1|NOTFOUND|NONE-1"); // asking again is free
    CHECK(join("NONE-2") == "PSYRELAY1|NOTFOUND|NONE-2" && join("NONE-3") == "PSYRELAY1|NOTFOUND|NONE-3");
    CHECK(join("NONE-4") == "PSYRELAY1|RATE_LIMIT" && join("QUIET") == "PSYRELAY1|RATE_LIMIT");
    CHECK(player.ask(register3("QUIET", "psychonauts")) == "PSYRELAY1|RATE_LIMIT");
    while (!host.receive().empty()) {}
    CHECK(join("OPEN").empty());
    // Advancing into the next minute resets the per-address guess count.
    now += std::chrono::seconds(60);
    CHECK(join("NONE-4") == "PSYRELAY1|NOTFOUND|NONE-4");
}

void test_host_ping() {
    RelayServer server;
    CHECK(server.start(0));
    Peer host(server), other(server), browser(server);
    CHECK(host.ask(register3("CAMP-1", "psychonauts")).starts_with(registered("CAMP-1")));
    const auto row = [&] { return browser.list("PSYRELAY1|LIST3|psychonauts")["CAMP-1"]; };
    for (const char* bad : {"0", "-4", "5001", "12x", ""}) CHECK(host.ask(std::string("PSYRELAY1|HOST_PING|CAMP-1|") + bad).empty());
    CHECK(other.ask("PSYRELAY1|HOST_PING|CAMP-1|42").empty()); // only the host can say
    CHECK(row().ends_with("|My room|13"));
    CHECK(host.ask("PSYRELAY1|HOST_PING|CAMP-1|42").empty());
    CHECK(row().ends_with("|My room|13|42"));
    CHECK(host.ask(register3("CAMP-1", "psychonauts")).starts_with(registered("CAMP-1"))); // kept by a refresh
    CHECK(row().ends_with("|My room|13|42"));
}

void test_menu_players() {
    RelayServer server;
    server.set_control_rate_limit(100000);
    set_games(server, "psychonauts, dcote");
    server.load_blocklist_text("badword");
    CHECK(server.start(0));
    const auto menu = [](const std::string& name, const std::string& state, const std::string& game = "psychonauts",
                         const std::string& version = "13") {
        return "PSYRELAY1|MENU|" + game + "|" + version + "|" + name + "|" + state;
    };
    const auto enter = [&](Peer& p, const std::string& text) {
        const std::string reply = p.ask(text);
        CHECK(reply.starts_with(kChallenge)); // nothing about others before the address is proven
        return p.ask(text + "|" + reply.substr(kChallenge.size()));
    };
    const auto settle = [] { std::this_thread::sleep_for(std::chrono::milliseconds(110)); };

    Peer raz(server), lili(server), watcher(server), old(server);
    CHECK(enter(raz, menu("Raz", "raz,1,2,3")) == "PSYRELAY1|MENU");
    const std::string seen = enter(lili, menu("Lili", "lili,4,5,6"));
    CHECK(seen.starts_with("PSYRELAY1|MENU|") && seen.ends_with("|Raz|raz,1,2,3"));
    CHECK(enter(watcher, menu("Watcher", "")).ends_with("|Raz|raz,1,2,3"));
    CHECK(enter(old, menu("Old", "raz,0,0,0", "psychonauts", "14")) == "PSYRELAY1|MENU"); // another version
    settle();
    const std::string mine = raz.ask(menu("Raz", "raz,7,8,9"));
    CHECK(mine.ends_with("|Lili|lili,4,5,6") && !has(mine, "Watcher") && !has(mine, "Old"));
    CHECK(raz.ask(menu("Raz", "raz,7,8,9")).empty()); // no more than ten answers a second

    settle();
    lili.ask("PSYRELAY1|MENU_LEAVE");
    CHECK(raz.ask(menu("Raz", "raz,7,8,9")) == "PSYRELAY1|MENU");
    settle();
    for (const char* bad : {"a b", "a;b", "a'b"}) CHECK(raz.ask(menu("Raz", bad)).empty());
    CHECK(raz.ask(menu("Raz", std::string(97, 'a'))).empty());
    CHECK(raz.ask(menu("Raz", "a", "other")).starts_with("PSYRELAY1|UNSUPPORTED_GAME"));
    raz.ask(menu("badword", "raz,7,8,9"));                 // a blocked name isn't shown to anyone
    CHECK(watcher.ask(menu("Watcher", "")) == "PSYRELAY1|MENU");
    CHECK(server.menu_player_count() == 3);
    Peer fourth(server), fifth(server);
    enter(fourth, menu("Four", "raz,0,0,0"));
    CHECK(fifth.ask(menu("Five", "raz,0,0,0") + "|" + fifth.ask(menu("Five", "raz,0,0,0")).substr(kChallenge.size())).empty());
    CHECK(server.menu_player_count() == RelayServer::kMaxMenuPlayersPerIp);
}

// Twelve players from their own addresses, with the longest names and states there can be
void test_menu_crowd() {
#ifdef __linux__ // only Linux has all of 127.0.0.0/8 to send from
    RelayServer server;
    server.set_control_rate_limit(100000);
    CHECK(server.start(0));
    constexpr int kPlayers = 12;
    const auto name = [](int i) { return std::string(30, 'N') + std::to_string(10 + i); };
    const auto state = [](int i) { return std::string(94, 's') + std::to_string(10 + i); };
    std::vector<int> sockets;
    const auto ask = [&](int i, const std::string& text) {
        sockaddr_in to{};
        to.sin_family = AF_INET;
        to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        to.sin_port = htons(server.local_port());
        CHECK(::sendto(sockets[i], text.data(), text.size(), 0, reinterpret_cast<sockaddr*>(&to), sizeof to) > 0);
        char buf[4096];
        for (int tries = 0; tries < 200; ++tries) {
            server.poll_once();
            const auto n = ::recv(sockets[i], buf, sizeof buf, MSG_DONTWAIT);
            if (n > 0) return std::string(buf, static_cast<std::size_t>(n));
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return std::string();
    };
    const auto menu = [&](int i) { return "PSYRELAY1|MENU|psychonauts|13|" + name(i) + "|" + state(i); };
    for (int i = 0; i < kPlayers; ++i) {
        sockets.push_back(::socket(AF_INET, SOCK_DGRAM, 0));
        sockaddr_in from{};
        from.sin_family = AF_INET;
        from.sin_addr.s_addr = htonl(0x7f020001u + static_cast<unsigned>(i));
        CHECK(::bind(sockets[i], reinterpret_cast<sockaddr*>(&from), sizeof from) == 0);
        const std::string challenge = ask(i, menu(i));
        CHECK(challenge.starts_with(kChallenge));
        CHECK(ask(i, menu(i) + "|" + challenge.substr(kChallenge.size())).starts_with("PSYRELAY1|MENU"));
    }
    CHECK(server.menu_player_count() == kPlayers);
    std::this_thread::sleep_for(std::chrono::milliseconds(110));
    const std::string seen = ask(0, menu(0));
    // The 8 newest, the newest first: a game that shows 6 takes the first 6, the same ones as before
    std::size_t at = 0;
    for (int i = kPlayers - 1; i >= kPlayers - 8; --i) {
        const auto next = seen.find("|" + name(i) + "|" + state(i), at);
        CHECK(next != std::string::npos);
        at = next + 1;
    }
    CHECK(RelayServer::kMenuPlayersShown == 8 && std::count(seen.begin(), seen.end(), '|') == 1 + 3 * 8);
    CHECK(seen.size() + 28 <= 1200); // one packet on any connection, and games drop answers over 2048
    for (const int s : sockets) ::close(s);
#endif
}

void test_security_and_connectivity_hardening() {
    // IPv4 canonicalization rejects non-canonical/invalid strings and trims whitespace.
    CHECK(UdpTransport::canonicalize_ipv4("127.0.0.1") == "127.0.0.1");
    CHECK(UdpTransport::canonicalize_ipv4("  10.0.0.5 \r\n") == "10.0.0.5");
    CHECK(UdpTransport::canonicalize_ipv4("0177.0.0.1").empty());
    CHECK(UdpTransport::canonicalize_ipv4("localhost").empty());
    CHECK(UdpTransport::canonicalize_ipv4("999.1.1.1").empty());

    // Content filter strips combining diacritical marks and preserves bundled entries on extra reload.
    {
        RelayServer server;
        server.load_blocklist_text("custombad");
        CHECK(server.start(0));
        Peer peer(server);
        CHECK(peer.ask("PSYRELAY1|REGISTER3|R-1|1|8|coop|A|Jack|1|0|steam support|psychonauts|13") ==
              "PSYRELAY1|BLOCKED_NAME|R-1");
        // "custombad" with UTF-8 combining acute accent (U+0301 = \xCC\x81) after 'c'
        CHECK(peer.ask("PSYRELAY1|REGISTER3|R-2|1|8|coop|A|Jack|1|0|c\xCC\x81ustombad|psychonauts|13") ==
              "PSYRELAY1|BLOCKED_NAME|R-2");
        // U+1CD0 (Vedic Tone Karshana, category Mn, UTF-8 \xE1\xB3\x90) inside a multi-word name
        CHECK(peer.ask("PSYRELAY1|REGISTER3|R-3|1|8|coop|A|Jack|1|0|hello c\xE1\xB3\x90ustombad|psychonauts|13") ==
              "PSYRELAY1|BLOCKED_NAME|R-3");
    }

    // Banning an IP immediately evicts active rooms, relay routes, and menu players.
    {
        RelayServer server;
        CHECK(server.start(0));
        Peer host(server), client(server);
        CHECK(host.ask(register3("EVICT1", "psychonauts")).starts_with(registered("EVICT1")));
        const std::string route = std::string("\x06") + "EVICT1" + std::string(16, 'e');
        send_join(client, "PSY2Q" + route);
        CHECK(host.receive().starts_with("PSY2Q" + route.substr(0, 7)));
        const std::string menu = "PSYRELAY1|MENU|psychonauts|13|Raz|raz,1,2,3";
        const std::string ch = host.ask(menu);
        CHECK(ch.starts_with(kChallenge));
        CHECK(host.ask(menu + "|" + ch.substr(kChallenge.size())) == "PSYRELAY1|MENU");
        CHECK(server.active_room_count() == 1 && server.menu_player_count() == 1);

        server.ban_ip(" 127.0.0.1 ");
        CHECK(server.active_room_count() == 0 && server.menu_player_count() == 0);
        CHECK(host.ask("PSYRELAY1|PING|psychonauts").empty());
    }

    // Host relay packet cap scales with active client routes in the room.
    {
        RelayServer server;
        CHECK(server.start(0));
        Peer host(server), c1(server), c2(server);
        CHECK(host.ask(register3("SCALE1", "psychonauts")).starts_with(registered("SCALE1")));
        const std::string r1 = std::string("\x06") + "SCALE1" + std::string(16, '1');
        const std::string r2 = std::string("\x06") + "SCALE1" + std::string(16, '2');
        send_join(c1, "PSY2Q" + r1);
        const std::string q1 = host.receive();
        CHECK(q1.starts_with("PSY2Q" + r1.substr(0, 7)) && q1.size() == 5 + r1.size());
        const std::string h1 = q1.substr(5); // the ID the host sees
        send_join(c2, "PSY2Q" + r2);
        const std::string q2 = host.receive();
        CHECK(q2.starts_with("PSY2Q" + r2.substr(0, 7)) && q2.size() == 5 + r2.size());
        const std::string h2 = q2.substr(5);

        // Complete join handshake for both clients so joined_count(room) == 2.
        host.send("PSY2K" + h1);
        CHECK(c1.receive() == "PSY2K" + r1);
        c1.send("PSY2R" + r1);
        CHECK(host.receive() == "PSY2R" + h1);
        host.send("PSY2D" + h1 + "hi");
        CHECK(c1.receive() == "PSY2D" + r1 + "hi");

        host.send("PSY2K" + h2);
        CHECK(c2.receive() == "PSY2K" + r2);
        c2.send("PSY2R" + r2);
        CHECK(host.receive() == "PSY2R" + h2);
        host.send("PSY2D" + h2 + "hi");
        CHECK(c2.receive() == "PSY2D" + r2 + "hi");

        // Wait for a fresh 1-second relay window, then send 4 packets to c1 and 4 to c2 (8 total).
        server.set_relay_rate_limit(4);
        std::this_thread::sleep_for(std::chrono::milliseconds(1100));
        int delivered = 0;
        for (int i = 0; i < 4; ++i) {
            host.send("PSY2D" + h1 + "a");
            if (!c1.receive().empty()) ++delivered;
            host.send("PSY2D" + h2 + "b");
            if (!c2.receive().empty()) ++delivered;
        }
        CHECK(delivered == 8);

        // The room's share can't all go to one player.
        std::this_thread::sleep_for(std::chrono::milliseconds(1100));
        delivered = 0;
        for (int i = 0; i < 6; ++i) {
            host.send("PSY2D" + h1 + "a");
            if (!c1.receive().empty()) ++delivered;
        }
        CHECK(delivered == 4);

        // Answers to joins have a share of their own, so many of them can't hold up the players.
        std::this_thread::sleep_for(std::chrono::milliseconds(1100));
        delivered = 0;
        for (int i = 0; i < 12; ++i) host.send("PSY2K" + h2);
        while (!c2.receive().empty()) ++delivered;
        CHECK(delivered == 4);
        host.send("PSY2D" + h1 + "a");
        CHECK(c1.receive() == "PSY2D" + r1 + "a");
    }

    // UdpTransport::wait_readable returns false when idle, and poll_receive drains >8 empty datagrams to reach real data.
    {
        UdpTransport rx, tx;
        CHECK(rx.bind(0) && tx.bind(0));
        CHECK(!rx.wait_readable(10));
#ifndef _WIN32
        const int raw = ::socket(AF_INET, SOCK_DGRAM, 0);
        CHECK(raw >= 0);
        sockaddr_in dst{};
        dst.sin_family = AF_INET;
        dst.sin_port = htons(rx.local_port());
        CHECK(::inet_pton(AF_INET, "127.0.0.1", &dst.sin_addr) == 1);
        for (int i = 0; i < 12; ++i) {
            CHECK(::sendto(raw, "", 0, 0, reinterpret_cast<const sockaddr*>(&dst), sizeof(dst)) == 0);
        }
        ::close(raw);
#endif
        CHECK(tx.send_to({"127.0.0.1", rx.local_port()}, {'o', 'k'}));
        CHECK(rx.wait_readable(100));
        ReceivedDatagram d;
        CHECK(rx.poll_receive(d) && d.payload.size() == 2);
    }
}

void test_content_filter_hardening() {
    ContentWordFilter filter;
    filter.load_extra_text("custombad");

    // Precomposed Latin diacritics and Cyrillic/Greek homoglyphs
    CHECK(filter.contains_blocked("f\xC3\xBC""ck"));              // fück
    CHECK(filter.contains_blocked("sh\xC3\xAFt"));               // shït
    CHECK(filter.contains_blocked("p\xD0\xBErn"));               // Cyrillic о (U+043E)
    CHECK(filter.contains_blocked("st\xD0\xB5""am supp\xD0\xBErt")); // Cyrillic е, о
    CHECK(filter.contains_blocked("sh\xD1\x96t"));               // Cyrillic і (U+0456)
    CHECK(filter.contains_blocked("f\xCE\xB1gg\xCE\xBFt"));      // Greek α, ο

    // Spaced/punctuated and 2-piece split obfuscation inside multi-word names
    CHECK(filter.contains_blocked("my f.u.c.k room"));
    CHECK(filter.contains_blocked("hi s-h-i-t lobby"));
    CHECK(filter.contains_blocked("my fu_ck room"));
    CHECK(filter.contains_blocked("my custom-bad lobby"));

    // Stretched repeated letters
    CHECK(filter.contains_blocked("fuuuuck"));
    CHECK(filter.contains_blocked("shiiit"));
    CHECK(filter.contains_blocked("my cuuustombaaad room"));
    CHECK(filter.contains_blocked("f.u.u.u.c.k"));

    // Context-aware ! -> i leetspeak without breaking trailing !
    CHECK(filter.contains_blocked("sh!t"));
    CHECK(filter.contains_blocked("b!tch"));
    CHECK(filter.contains_blocked("shit!"));

    // Non-false-positives (including supportive and everyday gaming names)
    CHECK(!filter.contains_blocked("class"));
    CHECK(!filter.contains_blocked("Scunthorpe"));
    CHECK(!filter.contains_blocked("bass"));
    CHECK(!filter.contains_blocked("Niger"));
    CHECK(!filter.contains_blocked("hello!"));
    CHECK(!filter.contains_blocked("Psychonauts Coop Lobby"));
    CHECK(!filter.contains_blocked("Trans Pride"));
    CHECK(!filter.contains_blocked("Trans Rights"));
    CHECK(!filter.contains_blocked("Booby Trap"));
    CHECK(!filter.contains_blocked("Transformer"));

    // An 's, 't or number before a word isn't the start of it
    CHECK(!filter.contains_blocked("Raz's Hit Squad"));
    CHECK(!filter.contains_blocked("Let\xE2\x80\x99s hit it"));
    CHECK(!filter.contains_blocked("Corey's Pics"));
    CHECK(!filter.contains_blocked("DON'T TRON"));
    CHECK(!filter.contains_blocked("5 hit combo"));
    CHECK(!filter.contains_blocked("Raz's\xE2\x80\x94Hit Squad")); // an em dash
    CHECK(!filter.contains_blocked("Ren\xC3\xA9's hit list"));
    CHECK(filter.contains_blocked("shi't lobby"));
    CHECK(filter.contains_blocked("sh\xC3\xAF\xE2\x80\x99t lobby"));
    CHECK(filter.contains_blocked("Raz's sh it"));
    CHECK(filter.contains_blocked("s hit"));
    CHECK(filter.contains_blocked("5 h 1 t"));
    CHECK(filter.contains_blocked("sh 1t"));
    CHECK(filter.contains_blocked("sh'it"));
    CHECK(filter.contains_blocked("fuck's"));

    // Anti-trans hate-speech phrases and plurals are blocked (including obfuscated forms)
    CHECK(filter.contains_blocked("anti trans"));
    CHECK(filter.contains_blocked("kill all trans"));
    CHECK(filter.contains_blocked("tr\xC3\xA4nnies"));
    CHECK(filter.contains_blocked("tr00ns"));

    // Updating the blocklist immediately evicts matching active rooms and hides matching active menu players.
    RelayServer server;
    server.set_control_rate_limit(100000);
    CHECK(server.start(0));
    Peer host(server), watcher(server);
    CHECK(host.ask("PSYRELAY1|REGISTER3|LIVE1|1|8|coop|CAMA|FreshTroll|1|0|Normal Room|psychonauts|13")
              .starts_with(registered("LIVE1")));
    const std::string m1 = "PSYRELAY1|MENU|psychonauts|13|FreshTroll|raz,1,2,3";
    const std::string ch1 = host.ask(m1);
    CHECK(ch1.starts_with(kChallenge));
    CHECK(host.ask(m1 + "|" + ch1.substr(kChallenge.size())) == "PSYRELAY1|MENU");
    const std::string m2 = "PSYRELAY1|MENU|psychonauts|13|Watcher|";
    const std::string ch2 = watcher.ask(m2);
    CHECK(ch2.starts_with(kChallenge));
    CHECK(has(watcher.ask(m2 + "|" + ch2.substr(kChallenge.size())), "FreshTroll"));
    CHECK(server.active_room_count() == 1);

    server.load_blocklist_text("freshtroll");
    CHECK(server.active_room_count() == 0);
    std::this_thread::sleep_for(std::chrono::milliseconds(110));
    CHECK(watcher.ask(m2) == "PSYRELAY1|MENU");
}

void test_lookup3_and_per_game_branding() {
    RelayServer server;
    SteadyTime now{std::chrono::seconds(120)};
    server.set_limit_clock([&] { return now; });
    set_games(server, "psychonauts, dcote");
    server.set_code_guess_limit(5); // 3 room registrations on 127.0.0.1 + 2 missing-code lookups
    server.set_server_label("Global Relay");
    server.set_motd("Global MOTD");
    server.set_game_label("dcote", "Innsmouth Relay");
    server.set_game_motd("dcote", "Beware the deep");
    CHECK(server.start(0));

    Peer host(server), dcote_host(server), hidden(server), client(server);

    // Per-game name and MOTD overrides in PING, with fallback to server-wide values.
    CHECK(client.ask("PSYRELAY1|PING|psychonauts") == "PSYRELAY1|PONG|0|0|Global Relay|Global MOTD");
    CHECK(client.ask("PSYRELAY1|PING|dcote") == "PSYRELAY1|PONG|0|0|Innsmouth Relay|Beware the deep");
    server.set_game_motd("dcote", "");
    CHECK(client.ask("PSYRELAY1|PING|dcote") == "PSYRELAY1|PONG|0|0|Innsmouth Relay|Global MOTD");

    // Register public psychonauts room, public dcote room, and unlisted psychonauts room.
    CHECK(host.ask(register3("CAMP-1", "psychonauts", "13")).starts_with(registered("CAMP-1")));
    CHECK(dcote_host.ask(register3("INNS-1", "dcote", "12")).starts_with(registered("INNS-1")));
    CHECK(hidden.ask(register3("PRIV-1", "psychonauts", "13", "0")).starts_with(registered("PRIV-1")));
    CHECK(host.ask("PSYRELAY1|HOST_PING|CAMP-1|37").empty());

    const auto lookup = [&](Peer& p, const std::string& game, const std::string& code) {
        const std::string cmd = "PSYRELAY1|LOOKUP3|" + game + "|" + code;
        const std::string reply = p.ask(cmd);
        if (!reply.starts_with(kChallenge)) return reply;
        return p.ask(cmd + "|" + reply.substr(kChallenge.size()));
    };

    // Unsupported game is rejected cleanly.
    CHECK(client.ask("PSYRELAY1|LOOKUP3|other|CAMP-1") == "PSYRELAY1|UNSUPPORTED_GAME|other");

    // Lookup requires a challenge before answering.
    CHECK(client.ask("PSYRELAY1|LOOKUP3|psychonauts|CAMP-1").starts_with(kChallenge));

    // Public room lookup returns game, version, player count, password flag, details, and host ping (never host IP).
    const std::string camp = lookup(client, "psychonauts", "CAMP-1");
    CHECK(camp == "PSYRELAY1|ROOM|CAMP-1|psychonauts|13|1|8|0|coop|CAMA|Jack|My room|37");
    CHECK(!has(camp, "127.0.0.1"));

    // Cross-game invite code lookup reveals the room's actual game so the launcher can warn the player.
    CHECK(lookup(client, "psychonauts", "INNS-1") == "PSYRELAY1|ROOM|INNS-1|dcote|12|1|8|0|coop|CAMA|Jack|My room");

    // Unlisted room lookup works with the exact code, and shares the anti-enumeration guess limit with missing rooms.
    CHECK(lookup(client, "psychonauts", "PRIV-1") == "PSYRELAY1|ROOM|PRIV-1|psychonauts|13|1|8|0|coop|CAMA|Jack|My room");
    CHECK(lookup(client, "psychonauts", "MISS-1") == "PSYRELAY1|NOTFOUND|MISS-1");
    CHECK(lookup(client, "psychonauts", "MISS-2") == "PSYRELAY1|NOTFOUND|MISS-2");
    CHECK(lookup(client, "psychonauts", "MISS-3") == "PSYRELAY1|RATE_LIMIT");
    // Public rooms remain lookupable even after exhausting the unlisted/missing guess budget.
    CHECK(lookup(client, "psychonauts", "CAMP-1") == camp);
    // Advancing into the next minute resets the guess budget.
    now += std::chrono::seconds(60);
    CHECK(lookup(client, "psychonauts", "MISS-3") == "PSYRELAY1|NOTFOUND|MISS-3");
}

void test_http_status_and_metrics() {
    RelayServer server;
    set_games(server, "psychonauts, dcote:1");
    server.set_server_label("Metrics Relay");
    CHECK(server.start(0));

    Peer host(server), client(server), extra(server);
    CHECK(host.ask(register3("MET-1", "dcote", "12")).starts_with(registered("MET-1")));
    CHECK(extra.ask(register3("MET-2", "dcote", "12")) == "PSYRELAY1|FULL"); // triggers full_table_drops_
    const std::string route = std::string("\x05") + "MET-1" + std::string(16, 'm');
    send_join(client, "PSY2Q" + route);
    CHECK(host.receive().starts_with(std::string("PSY2Q\x05") + "MET-1"));

    const std::string prom = server.build_prometheus_metrics();
    CHECK(has(prom, "psynet_up 1\n"));
    CHECK(has(prom, "psynet_rooms_public{game=\"dcote\"} 1\n"));
    CHECK(has(prom, "psynet_rooms_total{game=\"dcote\"} 1\n"));
    CHECK(has(prom, "psynet_rooms_limit{game=\"dcote\"} 1\n"));
    CHECK(has(prom, "psynet_players_in_rooms{game=\"dcote\"} 1\n"));
    CHECK(has(prom, "psynet_relayed_routes{game=\"dcote\"} 1\n"));
    CHECK(has(prom, "psynet_relayed_packets_total 1\n"));
    CHECK(server.relayed_byte_count() > 0);
    CHECK(has(prom, "psynet_relayed_bytes_total " + std::to_string(server.relayed_byte_count()) + "\n"));
    CHECK(has(prom, "psynet_drops_total{reason=\"full_table\"} 1\n"));
    CHECK(has(prom, "psynet_drops_total{reason=\"room_budget\"} 0\n"));

    HttpStatusServer http;
    CHECK(!http.start("not-an-ip", 0, nullptr, nullptr));
    CHECK(http.start(
        "127.0.0.1", 0,
        [&server]() { return server.build_status_json(); },
        [&server]() { return server.build_prometheus_metrics(); }));
    CHECK(http.is_running() && http.local_port() != 0);

#ifndef _WIN32
    const auto http_request = [&](const std::string& raw_req) {
        const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
        CHECK(fd >= 0);
        sockaddr_in dst{};
        dst.sin_family = AF_INET;
        dst.sin_port = htons(http.local_port());
        CHECK(::inet_pton(AF_INET, "127.0.0.1", &dst.sin_addr) == 1);
        CHECK(::connect(fd, reinterpret_cast<const sockaddr*>(&dst), sizeof(dst)) == 0);
        CHECK(::send(fd, raw_req.data(), raw_req.size(), 0) == static_cast<ssize_t>(raw_req.size()));

        timeval tv{};
        tv.tv_sec = 0;
        tv.tv_usec = 50000;
        ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

        std::string resp;
        char buf[1024];
        for (int i = 0; i < 40; ++i) {
            http.poll_once();
            const ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
            if (n > 0) {
                resp.append(buf, static_cast<std::size_t>(n));
            } else if (n == 0) {
                break;
            }
        }
        ::close(fd);
        return resp;
    };

    const std::string status_resp = http_request("GET /status HTTP/1.1\r\nHost: localhost\r\n\r\n");
    CHECK(status_resp.starts_with("HTTP/1.1 200 OK\r\n"));
    CHECK(has(status_resp, "application/json"));
    CHECK(has(status_resp, "\"server_name\": \"Metrics Relay\""));
    CHECK(has(status_resp, "\"code\": \"MET-1\""));

    const std::string metrics_resp = http_request("GET /metrics HTTP/1.1\r\nHost: localhost\r\n\r\n");
    CHECK(metrics_resp.starts_with("HTTP/1.1 200 OK\r\n"));
    CHECK(has(metrics_resp, "text/plain; version=0.0.4"));
    CHECK(has(metrics_resp, "psynet_rooms_public{game=\"dcote\"} 1\n"));

    const std::string health_resp = http_request("GET /healthz HTTP/1.1\r\nHost: localhost\r\n\r\n");
    CHECK(health_resp.starts_with("HTTP/1.1 200 OK\r\n") && health_resp.ends_with("\r\n\r\nok\n"));

    const std::string head_resp = http_request("HEAD /healthz HTTP/1.1\r\nHost: localhost\r\n\r\n");
    CHECK(head_resp.starts_with("HTTP/1.1 200 OK\r\n") && head_resp.ends_with("\r\n\r\n"));

    const std::string missing_resp = http_request("GET /nope HTTP/1.1\r\nHost: localhost\r\n\r\n");
    CHECK(missing_resp.starts_with("HTTP/1.1 404 Not Found\r\n"));

    const std::string post_resp = http_request("POST /metrics HTTP/1.1\r\nHost: localhost\r\n\r\n");
    CHECK(post_resp.starts_with("HTTP/1.1 405 Method Not Allowed\r\n"));
#endif
    http.stop();
}

void test_security_checks_49() {
    // Pattern validator unit checks
    CHECK(is_valid_level_for_game("psychonauts", "CU"));
    CHECK(is_valid_level_for_game("psychonauts", "CAMA"));
    CHECK(is_valid_level_for_game("psychonauts", "MMI1"));
    CHECK(is_valid_level_for_game("psychonauts", "CAMA_NIGHT"));
    CHECK(!is_valid_level_for_game("psychonauts", "01_HOUSE"));
    CHECK(!is_valid_level_for_game("psychonauts", "cama"));
    CHECK(!is_valid_level_for_game("psychonauts", "DE_DUST2"));
    CHECK(!is_valid_level_for_game("psychonauts", "CAMA_TOOLONGSUFFIX"));
    CHECK(is_valid_level_for_game("dcote", "01_HOUSE")); // no strict level pattern set for dcote
    CHECK(is_valid_mode_for_game("psychonauts", "coop"));
    CHECK(is_valid_mode_for_game("psychonauts", "custom_mod-2"));
    CHECK(!is_valid_mode_for_game("psychonauts", ""));
    CHECK(!is_valid_mode_for_game("psychonauts", "bad mode!"));

    RelayServer server;
    set_games(server, "psychonauts, dcote");
    CHECK(server.start(0));
    Peer host(server), host2(server), old_peer(server), browser(server);

    // 1. close-room evicts active room, blocks re-registration, and reopen-room allows it again.
    CHECK(host.ask(register3("BAD-1", "psychonauts", "13")).starts_with(registered("BAD-1")));
    CHECK(server.active_room_count() == 1);
    server.load_closed_rooms_text("# comment\nBAD-1 # griefing (2026-12-29)\n");
    CHECK(server.closed_room_count() == 1);
    CHECK(server.active_room_count() == 0);
    CHECK(!server.load_closed_rooms_text("bad/code!\n"));
    CHECK(!server.load_closed_rooms_text("GOOD-1\nbad/code!\n"));
    CHECK(server.closed_room_count() == 1); // invalid edit keeps existing closures
    CHECK(host.ask(register3("BAD-1", "psychonauts", "13")) == "PSYRELAY1|ROOM_CLOSED|BAD-1");
    CHECK(server.active_room_count() == 0);
    server.reopen_room("BAD-1");
    CHECK(host.ask(register3("BAD-1", "psychonauts", "13")).starts_with(registered("BAD-1")));

    // 2. min_protocol_version refused with UPDATE_REQUIRED on REGISTER3 and MENU; newer versions still allowed.
    CHECK(old_peer.ask(register3("OLD-1", "psychonauts", "12")) == "PSYRELAY1|UPDATE_REQUIRED|psychonauts|13");
    CHECK(old_peer.ask(register3("OLD-2", "dcote", "11")) == "PSYRELAY1|UPDATE_REQUIRED|dcote|12");
    CHECK(old_peer.ask("PSYRELAY1|MENU|psychonauts|12|OldRaz|raz,1,2,3") == "PSYRELAY1|UPDATE_REQUIRED|psychonauts|13");
    CHECK(old_peer.ask("PSYRELAY1|MENU|dcote|11|OldJack|jack,1,2,3") == "PSYRELAY1|UPDATE_REQUIRED|dcote|12");
    CHECK(old_peer.ask(register3("NEW-1", "psychonauts", "99")).starts_with(registered("NEW-1")));

    // 3. Level/mode checks: unknown Psychonauts level stays joinable by code but is hidden from LIST3;
    //    custom mod modes on valid Psychonauts levels stay publicly listed.
    CHECK(host2.ask("PSYRELAY1|REGISTER3|MOD-1|1|8|tag_blitz|MCTC|Raz|1|0|Mod Room|psychonauts|13")
              .starts_with(registered("MOD-1")));
    CHECK(old_peer.ask("PSYRELAY1|REGISTER3|FOR-1|1|8|coop|01_HOUSE|Other|1|0|Foreign|psychonauts|13")
              .starts_with(registered("FOR-1")));
    const auto listed = browser.list("PSYRELAY1|LIST3|psychonauts");
    CHECK(listed.count("MOD-1") == 1);
    CHECK(listed.count("BAD-1") == 1);
    CHECK(listed.count("NEW-1") == 1);
    CHECK(listed.count("FOR-1") == 0);
}

void test_host_secret_32() {
    RelayServer server;
    set_games(server, "psychonauts");
    CHECK(server.start(0));
    Peer old_host(server), host(server), moved_host(server), browser(server);

    // Older client (never uses secret) continues to work by source endpoint.
    const std::string old_reg = old_host.ask(register3("OLD-SEC", "psychonauts", "13"));
    CHECK(old_reg.starts_with(registered("OLD-SEC")));
    CHECK(old_host.ask(register3("OLD-SEC", "psychonauts", "13")).starts_with(registered("OLD-SEC")));
    CHECK(old_host.ask("PSYRELAY1|HOST_PING|OLD-SEC|25").empty());
    old_host.ask("PSYRELAY1|UNREGISTER|OLD-SEC");
    CHECK(server.active_room_count() == 0);
    CHECK(server.host_secret_room_count() == 0);

    // New host receives a 32-hex secret in REGISTERED.
    const std::string reg = host.ask(register3("SEC-1", "psychonauts", "13"));
    const std::size_t last_bar = reg.rfind('|');
    CHECK(last_bar != std::string::npos);
    const std::string secret = reg.substr(last_bar + 1);
    CHECK(secret.size() == 32);

    // Once used, host_secret_rooms increments and updates without the secret are rejected even from the original port.
    CHECK(host.ask("PSYRELAY1|HOST_PING|SEC-1|33|" + secret).empty());
    CHECK(server.host_secret_room_count() == 1);
    CHECK(has(server.build_status_json(), "\"host_secret_rooms\": 1"));
    CHECK(host.ask(register3("SEC-1", "psychonauts", "13")) == "PSYRELAY1|TAKEN|SEC-1");
    CHECK(host.ask(register3("SEC-1", "psychonauts", "13") + "|" + std::string(32, '0')) == "PSYRELAY1|TAKEN|SEC-1");

    // Host behind a NAT port change can refresh and update ping using the secret.
    CHECK(moved_host.ask(register3("SEC-1", "psychonauts", "13") + "|" + secret).starts_with(registered("SEC-1")));
    CHECK(moved_host.ask("PSYRELAY1|HOST_PING|SEC-1|44|" + secret).empty());
    CHECK(browser.list("PSYRELAY1|LIST3|psychonauts")["SEC-1"].ends_with("|44"));

    // Unregister without secret fails; unregister with secret succeeds even from the moved port.
    host.ask("PSYRELAY1|UNREGISTER|SEC-1");
    CHECK(server.active_room_count() == 1);
    moved_host.ask("PSYRELAY1|UNREGISTER|SEC-1|" + secret);
    CHECK(server.active_room_count() == 0);
    CHECK(server.host_secret_room_count() == 0);
}

void test_join_token_32() {
    RelayServer server;
    set_games(server, "psychonauts");
    CHECK(server.start(0));
    Peer host(server), priv_host(server), player(server);

    CHECK(host.ask(register3("TOK-PUB", "psychonauts", "13")).starts_with(registered("TOK-PUB")));
    CHECK(priv_host.ask(register3("TOK-PRV", "psychonauts", "13", "0")).starts_with(registered("TOK-PRV")));

    const std::string q_pub = "PSY2Q" + std::string("\x07") + "TOK-PUB" + std::string(16, 't');
    const std::string q_prv = "PSY2Q" + std::string("\x07") + "TOK-PRV" + std::string(16, 'p');
    const std::string q_miss = "PSY2Q" + std::string("\x07") + "TOK-MIS" + std::string(16, 'm');

    // Missing room, private room, and public room all answer identically with LIST_CHALLENGE until proven.
    CHECK(player.ask(q_miss).starts_with(kChallenge));
    CHECK(player.ask(q_prv).starts_with(kChallenge));
    const std::string ch = player.ask(q_pub);
    CHECK(ch.starts_with(kChallenge));
    CHECK(host.receive().empty()); // host never sees an unproven join request
    CHECK(server.join_token_route_count() == 0);

    // Invalid token also returns LIST_CHALLENGE and does not touch the host.
    CHECK(player.ask(q_pub + "1-1").starts_with(kChallenge));
    CHECK(host.receive().empty());

    // Valid token allocates the route, strips the token before forwarding to the host, and updates live count.
    const std::string token = ch.substr(kChallenge.size());
    player.send(q_pub + token);
    const std::string forwarded = host.receive();
    CHECK(forwarded.size() == q_pub.size());
    CHECK(forwarded.starts_with("PSY2Q" + std::string("\x07") + "TOK-PUB"));
    CHECK(server.join_token_route_count() == 1);
    CHECK(has(server.build_status_json(), "\"join_token_routes\": 1"));

    // After answering the challenge, missing room returns NOTFOUND.
    CHECK(player.ask(q_miss + token) == "PSYRELAY1|NOTFOUND|TOK-MIS");
}

} // namespace

int main() {
    test_games_setting();
    test_rooms_stay_in_their_game();
    test_known_games();
    test_signatures();
    test_key_settings();
    test_official_rooms();
    test_server_for_one_game();
    test_address_limits();
    test_room_limits();
    test_bad_input();
    test_ownership_bans_and_rate();
    test_relay_routes();
    test_relay_limits();
    test_unfinished_joins();
    test_proven_hosts();
    test_code_guesses();
    test_host_ping();
    test_menu_players();
    test_menu_crowd();
    test_security_and_connectivity_hardening();
    test_content_filter_hardening();
    test_lookup3_and_per_game_branding();
    test_http_status_and_metrics();
    test_security_checks_49();
    test_host_secret_32();
    test_join_token_32();
    std::cout << "All server tests passed\n";
}

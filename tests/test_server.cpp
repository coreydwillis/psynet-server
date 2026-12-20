#include "psynet/relay_server.h"

#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <map>
#include <string>
#include <thread>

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

    explicit Peer(RelayServer& s) : server(s) { CHECK(socket.bind(0)); }

    void send(const std::string& text) {
        CHECK(socket.send_to({"127.0.0.1", server.local_port()}, {text.begin(), text.end()}));
    }
    std::string receive() {
        ReceivedDatagram d;
        for (int i = 0; i < 30; ++i) {
            server.poll_once();
            if (socket.poll_receive(d)) return {d.payload.begin(), d.payload.end()};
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

std::string register2(const std::string& code) {
    return "PSYRELAY1|REGISTER2|" + code + "|1|16|coop|CAMA|Raz|1|0|My camp";
}
std::string register3(const std::string& code, const std::string& game, const std::string& version = "7",
                      const std::string& is_public = "1") {
    return "PSYRELAY1|REGISTER3|" + code + "|1|8|coop|01_HOUSE|Jack|" + is_public + "|0|My room|" + game + "|" + version;
}
std::string registered(const std::string& code) { return "PSYRELAY1|REGISTERED|" + code + "|127.0.0.1|"; }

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
    Peer old_host(server), psy_host(server), dcote_host(server), hidden_host(server), browser(server);
    CHECK(old_host.ask(register2("CAMP-1")).starts_with(registered("CAMP-1")));
    CHECK(psy_host.ask(register3("CAMP-2", "psychonauts", "12")).starts_with(registered("CAMP-2")));
    CHECK(dcote_host.ask(register3("INNS-1", "dcote")).starts_with(registered("INNS-1")));
    CHECK(hidden_host.ask(register3("INNS-2", "dcote", "7", "0")).starts_with(registered("INNS-2")));

    // Older Psychonauts launchers see only Psychonauts rooms, with the line they know.
    auto rooms = browser.list("PSYRELAY1|LIST2");
    CHECK(rooms.size() == 2 && rooms.count("CAMP-1") && rooms.count("CAMP-2"));
    CHECK(rooms["CAMP-1"] == "PSYRELAY1|LOBBY|CAMP-1|0.0.0.0|27777|1|16|coop|CAMA|Raz|0|My camp");
    rooms = browser.list("PSYRELAY1|LIST3|psychonauts");
    CHECK(rooms.size() == 2 && rooms["CAMP-1"].ends_with("|My camp|0") && rooms["CAMP-2"].ends_with("|12"));
    rooms = browser.list("PSYRELAY1|LIST3|dcote");
    CHECK(rooms.size() == 1);
    CHECK(rooms["INNS-1"] == "PSYRELAY1|LOBBY|INNS-1|0.0.0.0|27777|1|8|coop|01_HOUSE|Jack|0|My room|7");
    CHECK(browser.list("PSYRELAY1|LIST").empty());

    CHECK(browser.ask("PSYRELAY1|PING") == "PSYRELAY1|PONG|2|2");
    CHECK(browser.ask("PSYRELAY1|PING|dcote") == "PSYRELAY1|PONG|1|2");
    const std::string challenge = browser.ask("PSYRELAY1|GAMES");
    CHECK(challenge.starts_with(kChallenge));
    CHECK(browser.ask("PSYRELAY1|GAMES|" + challenge.substr(kChallenge.size())) ==
          "PSYRELAY1|GAMES|psychonauts:2:2:128|dcote:1:2:128");

    // Codes are shared by every game, and a room can't change game.
    CHECK(browser.ask(register3("CAMP-1", "dcote")) == "PSYRELAY1|TAKEN|CAMP-1");
    CHECK(dcote_host.ask(register3("INNS-1", "psychonauts")) == "PSYRELAY1|TAKEN|INNS-1");
    // A Psychonauts host that updates from REGISTER2 keeps its room.
    CHECK(old_host.ask(register3("CAMP-1", "psychonauts")).starts_with(registered("CAMP-1")));

    const std::string json = server.build_status_json();
    CHECK(has(json, "\"game\": \"dcote\", \"version\": 7"));
    CHECK(has(json, "{\"id\": \"dcote\", \"public_rooms\": 1, \"total_rooms\": 2, \"max_rooms\": 128}"));
    CHECK(!has(json, "INNS-2"));
}

void test_server_for_one_game() {
    RelayServer server;
    set_games(server, "dcote");
    CHECK(server.start(0));
    Peer peer(server);
    CHECK(peer.ask(register2("CAMP-1")) == "PSYRELAY1|INVALID_ROOM|CAMP-1");
    CHECK(peer.ask(register3("CAMP-1", "psychonauts")) == "PSYRELAY1|UNSUPPORTED_GAME|psychonauts");
    CHECK(peer.ask("PSYRELAY1|LIST3|psychonauts") == "PSYRELAY1|UNSUPPORTED_GAME|psychonauts");
    CHECK(peer.ask("PSYRELAY1|PING|psychonauts") == "PSYRELAY1|UNSUPPORTED_GAME|psychonauts");
    CHECK(peer.ask("PSYRELAY1|REGISTER|CAMP-1|1|16|coop|CAMA|Raz") == "PSYRELAY1|INVALID_ROOM|CAMP-1");
    CHECK(peer.list("PSYRELAY1|LIST2").empty());
    CHECK(peer.ask("PSYRELAY1|PING") == "PSYRELAY1|PONG|0|0");
    CHECK(server.active_room_count() == 0);
    CHECK(peer.ask(register3("INNS-1", "dcote")).starts_with(registered("INNS-1")));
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
    CHECK(peer.ask(register2("P-1")).starts_with(registered("P-1")));
    CHECK(peer.ask(register2("P-2")).starts_with(registered("P-2")));
    CHECK(peer.ask(register2("P-3")) == "PSYRELAY1|FULL");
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
    CHECK(peer.ask("PSYRELAY1|REGISTER3|R-1|1|8|coop|A|Jack|1|0|steam support|dcote|1") == "PSYRELAY1|BLOCKED_NAME|R-1");
    for (const char* ignored : {"PSYRELAY1|LIST3", "PSYRELAY1|LIST3|", "PSYRELAY1|LIST3|../x", "PSYRELAY1|PING|<b>",
                                "PSYRELAY1|LIST3|dcote|1-1", "PSYRELAY1|LIST3|dcote|1-1|2"})
        CHECK(peer.ask(ignored).empty());
    CHECK(server.active_room_count() == 0);

    // LIST3 is challenged even when LIST2 isn't, and a token works once and only for its own socket.
    const std::string challenge = peer.ask("PSYRELAY1|LIST3|dcote");
    CHECK(challenge.starts_with(kChallenge));
    const std::string answer = "PSYRELAY1|LIST3|dcote|" + challenge.substr(kChallenge.size());
    CHECK(other.ask(answer).empty());
    CHECK(peer.ask(answer) == "PSYRELAY1|LIST_END|0");
    CHECK(peer.ask(answer).empty());
    CHECK(peer.ask("PSYRELAY1|LIST2") == "PSYRELAY1|LIST_END|0");
    server.set_require_list_proof(true);
    CHECK(peer.ask("PSYRELAY1|LIST2").starts_with(kChallenge));
}

void test_ownership_bans_and_rate() {
    RelayServer server;
    CHECK(server.start(0));
    Peer owner(server), attacker(server);
    CHECK(owner.ask(register2("SAFE")).starts_with(registered("SAFE")));
    CHECK(attacker.ask(register2("SAFE")) == "PSYRELAY1|TAKEN|SAFE");
    attacker.send("PSYRELAY1|UNREGISTER|SAFE");
    CHECK(attacker.receive().empty() && server.active_room_count() == 1);
    CHECK(attacker.ask("PSYRELAY1|JOIN|SAFE") == "PSYRELAY1|ERROR|SAFE|PSYNET2_REQUIRED");
    server.load_ip_banlist_text("# notes\n127.0.0.1 # spam\n");
    CHECK(attacker.ask("PSYRELAY1|PING").empty());
    server.load_ip_banlist_text("");
    server.set_control_rate_limit(3);
    std::this_thread::sleep_for(std::chrono::milliseconds(1100));
    bool limited = false;
    for (int i = 0; i < 6; ++i) limited |= attacker.ask("PSYRELAY1|PING") == "PSYRELAY1|RATE_LIMIT";
    CHECK(limited);
}

// The relay forwards one room's frames to its own host and player, whatever the game.
void test_relay_routes() {
    RelayServer server;
    set_games(server, "psychonauts, dcote");
    CHECK(server.start(0));
    Peer psy_host(server), dcote_host(server), player(server), stranger(server);
    CHECK(psy_host.ask(register2("CAMP-1")).starts_with(registered("CAMP-1")));
    CHECK(dcote_host.ask(register3("INNS-1", "dcote")).starts_with(registered("INNS-1")));
    const std::string route = std::string("\x06") + "INNS-1" + std::string(16, 'i');
    player.send("PSY2Q" + route);
    CHECK(dcote_host.receive() == "PSY2Q" + route);
    CHECK(psy_host.receive().empty());
    dcote_host.send("PSY2D" + route + "secret");
    CHECK(player.receive() == "PSY2D" + route + "secret");
    psy_host.send("PSY2D" + route + "wrong");
    stranger.send("PSY2D" + route + "wrong");
    CHECK(player.receive().empty() && dcote_host.receive().empty());
}

} // namespace

int main() {
    test_games_setting();
    test_rooms_stay_in_their_game();
    test_server_for_one_game();
    test_room_limits();
    test_bad_input();
    test_ownership_bans_and_rate();
    test_relay_routes();
    std::cout << "All server tests passed\n";
}

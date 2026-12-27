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
    Peer camp_host(server), psy_host(server), dcote_host(server), hidden_host(server), browser(server);
    CHECK(camp_host.ask(register3("CAMP-1", "psychonauts")).starts_with(registered("CAMP-1")));
    CHECK(psy_host.ask(register3("CAMP-2", "psychonauts", "12")).starts_with(registered("CAMP-2")));
    CHECK(dcote_host.ask(register3("INNS-1", "dcote")).starts_with(registered("INNS-1")));
    CHECK(hidden_host.ask(register3("INNS-2", "dcote", "7", "0")).starts_with(registered("INNS-2")));

    auto rooms = browser.list("PSYRELAY1|LIST3|psychonauts");
    CHECK(rooms.size() == 2 && rooms["CAMP-1"].ends_with("|My room|7") && rooms["CAMP-2"].ends_with("|12"));
    rooms = browser.list("PSYRELAY1|LIST3|dcote");
    CHECK(rooms.size() == 1);
    CHECK(rooms["INNS-1"] == "PSYRELAY1|LOBBY|INNS-1|0.0.0.0|27777|1|8|coop|01_HOUSE|Jack|0|My room|7");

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
    CHECK(has(json, "\"game\": \"dcote\", \"version\": 7"));
    CHECK(has(json, "{\"id\": \"dcote\", \"public_rooms\": 1, \"total_rooms\": 2, \"max_rooms\": 128}"));
    CHECK(!has(json, "INNS-2"));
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
    CHECK(peer.ask("PSYRELAY1|REGISTER3|R-1|1|8|coop|A|Jack|1|0|steam support|dcote|1") == "PSYRELAY1|BLOCKED_NAME|R-1");
    CHECK(peer.ask("PSYRELAY1|REGISTER3|R-1|1|8|steam_support|A|Jack|1|0|Room|dcote|1") == "PSYRELAY1|BLOCKED_NAME|R-1");
    CHECK(peer.ask("PSYRELAY1|REGISTER3|R-1|1|8|coop|steam-support|Jack|1|0|Room|dcote|1") == "PSYRELAY1|BLOCKED_NAME|R-1");
    // Commands from before rooms had a game are gone, so old clients get no answer.
    for (const char* ignored : {"PSYRELAY1|REGISTER|R-1|1|16|coop|CAMA|Raz", "PSYRELAY1|LIST", "PSYRELAY1|LIST2",
                                "PSYRELAY1|REGISTER2|R-1|1|16|coop|CAMA|Raz|1|0|My camp", "PSYRELAY1|JOIN|R-1",
                                "PSYRELAY1|PING", "PSYR\x03R-1hello", "PSYRELAY1|LIST3", "PSYRELAY1|LIST3|", "PSYRELAY1|LIST3|../x", "PSYRELAY1|PING|<b>",
                                "PSYRELAY1|LIST3|dcote|1-1", "PSYRELAY1|LIST3|dcote|1-1|2"})
        CHECK(peer.ask(ignored).empty());
    CHECK(server.active_room_count() == 0);

    // A list is always challenged, and a token works once and only for its own socket.
    const std::string challenge = peer.ask("PSYRELAY1|LIST3|dcote");
    CHECK(challenge.starts_with(kChallenge));
    const std::string answer = "PSYRELAY1|LIST3|dcote|" + challenge.substr(kChallenge.size());
    CHECK(other.ask(answer).empty());
    CHECK(peer.ask(answer) == "PSYRELAY1|LIST_END|0");
    CHECK(peer.ask(answer).empty());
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
    server.load_ip_banlist_text("198.51.100.0/24\n127.0.0.99/8 # range\n1.2.3\n1.2.3.256\n10.0.0.0/33\n0.0.0.0/0\n::1\nhost\n\n# note\n");
    CHECK(server.banned_ip_count() == 2 && server.skipped_ban_count() == 6);
    CHECK(attacker.ask("PSYRELAY1|PING|psychonauts").empty());
    std::string many;
    for (int i = 0; i < 1005; ++i) many += "10." + std::to_string(i / 256) + "." + std::to_string(i % 256) + ".0/24\n";
    RelayServer full;
    full.load_ip_banlist_text(many);
    CHECK(full.banned_ip_count() == RelayServer::kMaxBannedRanges && full.skipped_ban_count() == 5);
    server.unban_ip("127.0.0.0/8");
    CHECK(attacker.ask("PSYRELAY1|PING|psychonauts") == "PSYRELAY1|PONG|0|0");
    server.load_ip_banlist_text("");
    server.set_control_rate_limit(3);
    std::this_thread::sleep_for(std::chrono::milliseconds(1100));
    bool limited = false;
    for (int i = 0; i < 6; ++i) limited |= attacker.ask("PSYRELAY1|PING|psychonauts") == "PSYRELAY1|RATE_LIMIT";
    CHECK(limited);
}

// The relay forwards one room's frames to its own host and player, whatever the game.
void test_relay_routes() {
    RelayServer server;
    set_games(server, "psychonauts, dcote");
    CHECK(server.start(0));
    Peer psy_host(server), dcote_host(server), player(server), stranger(server);
    CHECK(psy_host.ask(register3("CAMP-1", "psychonauts")).starts_with(registered("CAMP-1")));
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

// One address can't take all of a room's join slots, and a room's relayed bytes are capped.
void test_relay_limits() {
    RelayServer server;
    server.set_relay_room_bytes_per_sec(4096);
    CHECK(server.start(0));
    Peer host(server), flooder(server);
    CHECK(host.ask(register3("CAMP-9", "psychonauts")).starts_with(registered("CAMP-9")));
    int opened = 0;
    const auto open_route = [&](char c) { flooder.send("PSY2Q" + std::string("\x06") + "CAMP-9" + std::string(16, c)); };
    for (char c = 'a'; c < 'a' + 10; ++c) {
        open_route(c);
        if (!host.receive().empty()) ++opened;
        else CHECK(flooder.receive() == "PSYRELAY1|ROOM_BUSY|CAMP-9");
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
    CHECK(host.receive().ends_with(std::string(16, 'z')));
    server.set_route_quiet_time(std::chrono::minutes(1)); // however slow this computer is
    open_route('y');
    CHECK(host.receive().empty() && flooder.receive() == "PSYRELAY1|ROOM_BUSY|CAMP-9");
    open_route('h'); // the quiet one lost its place
    CHECK(host.receive().empty() && flooder.receive() == "PSYRELAY1|ROOM_BUSY|CAMP-9");

    const std::string route = std::string("\x06") + "CAMP-9" + std::string(16, 'a');
    const std::string payload(1000, 'x');
    int delivered = 0;
    for (int i = 0; i < 8; ++i) {
        host.send("PSY2D" + route + payload);
        if (!flooder.receive().empty()) ++delivered;
    }
    CHECK(delivered >= 2 && delivered < 8);
}

void test_host_ping() {
    RelayServer server;
    CHECK(server.start(0));
    Peer host(server), other(server), browser(server);
    CHECK(host.ask(register3("CAMP-1", "psychonauts")).starts_with(registered("CAMP-1")));
    const auto row = [&] { return browser.list("PSYRELAY1|LIST3|psychonauts")["CAMP-1"]; };
    for (const char* bad : {"0", "-4", "5001", "12x", ""}) CHECK(host.ask(std::string("PSYRELAY1|HOST_PING|CAMP-1|") + bad).empty());
    CHECK(other.ask("PSYRELAY1|HOST_PING|CAMP-1|42").empty()); // only the host can say
    CHECK(row().ends_with("|My room|7"));
    CHECK(host.ask("PSYRELAY1|HOST_PING|CAMP-1|42").empty());
    CHECK(row().ends_with("|My room|7|42"));
    CHECK(host.ask(register3("CAMP-1", "psychonauts")).starts_with(registered("CAMP-1"))); // kept by a refresh
    CHECK(row().ends_with("|My room|7|42"));
}

void test_menu_players() {
    RelayServer server;
    server.set_control_rate_limit(100000);
    set_games(server, "psychonauts, dcote");
    server.load_blocklist_text("badword");
    CHECK(server.start(0));
    const auto menu = [](const std::string& name, const std::string& state, const std::string& game = "psychonauts",
                         const std::string& version = "7") {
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
    CHECK(enter(old, menu("Old", "raz,0,0,0", "psychonauts", "6")) == "PSYRELAY1|MENU"); // another version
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
        CHECK(peer.ask("PSYRELAY1|REGISTER3|R-1|1|8|coop|A|Jack|1|0|steam support|psychonauts|1") ==
              "PSYRELAY1|BLOCKED_NAME|R-1");
        // "custombad" with UTF-8 combining acute accent (U+0301 = \xCC\x81) after 'c'
        CHECK(peer.ask("PSYRELAY1|REGISTER3|R-2|1|8|coop|A|Jack|1|0|c\xCC\x81ustombad|psychonauts|1") ==
              "PSYRELAY1|BLOCKED_NAME|R-2");
    }

    // Banning an IP immediately evicts active rooms, relay routes, and menu players.
    {
        RelayServer server;
        CHECK(server.start(0));
        Peer host(server), client(server);
        CHECK(host.ask(register3("EVICT1", "psychonauts")).starts_with(registered("EVICT1")));
        const std::string route = std::string("\x06") + "EVICT1" + std::string(16, 'e');
        client.send("PSY2Q" + route);
        CHECK(host.receive() == "PSY2Q" + route);
        const std::string menu = "PSYRELAY1|MENU|psychonauts|7|Raz|raz,1,2,3";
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
        server.set_relay_rate_limit(4);
        CHECK(server.start(0));
        Peer host(server), c1(server), c2(server);
        CHECK(host.ask(register3("SCALE1", "psychonauts")).starts_with(registered("SCALE1")));
        const std::string r1 = std::string("\x06") + "SCALE1" + std::string(16, '1');
        const std::string r2 = std::string("\x06") + "SCALE1" + std::string(16, '2');
        c1.send("PSY2Q" + r1);
        CHECK(host.receive() == "PSY2Q" + r1);
        c2.send("PSY2Q" + r2);
        CHECK(host.receive() == "PSY2Q" + r2);

        // Wait for a fresh 1-second relay window, then send 4 packets to c1 and 4 to c2 (8 total).
        std::this_thread::sleep_for(std::chrono::milliseconds(1100));
        int delivered = 0;
        for (int i = 0; i < 4; ++i) {
            host.send("PSY2D" + r1 + "a");
            if (!c1.receive().empty()) ++delivered;
            host.send("PSY2D" + r2 + "b");
            if (!c2.receive().empty()) ++delivered;
        }
        CHECK(delivered == 8);
    }

    // UdpTransport::wait_readable returns false when idle and true once data arrives.
    {
        UdpTransport rx, tx;
        CHECK(rx.bind(0) && tx.bind(0));
        CHECK(!rx.wait_readable(10));
        CHECK(tx.send_to({"127.0.0.1", rx.local_port()}, {'o', 'k'}));
        CHECK(rx.wait_readable(100));
        ReceivedDatagram d;
        CHECK(rx.poll_receive(d) && d.payload.size() == 2);
    }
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
    test_relay_limits();
    test_host_ping();
    test_menu_players();
    test_security_and_connectivity_hardening();
    std::cout << "All server tests passed\n";
}

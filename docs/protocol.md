# Protocol

Messages are UDP datagrams to port 27779. Directory messages are UTF-8 text with fields separated by `|`, up to 512 bytes. Don't add a newline.

## Adding a Game

[Your Own Game or Version](../CONTRIBUTING.md) has the whole way, from trying a game on your own server to adding it here. In short:

1. Pick an ID: 1 to 16 characters from `a-z`, `0-9`, `-` and `_`.
2. Register rooms with `REGISTER3` and list them with `LIST3`, using that ID.
3. Use your own key-exchange context or protocol check in the game's traffic. Then a player who types another game's room code is refused cleanly.
4. Ask server operators to add the ID to `PSYNET_GAMES`.

IDs in use are listed in the shared [`games.json`](../games.json) registry (`psychonauts`, `dcote`), along with their display names, protocol versions, and project links. Launchers can fetch `games.json` to map IDs to display names. `current_protocol_version` is the newest release's number, and `min_protocol_version` is the oldest one that can still play with it. When a game raises its number, change it in `games.json` and `include/psynet/game_registry.h`.

## Register a Room

Send from the host's game socket, because the relay sends that room's traffic to the address this comes from.

```text
PSYRELAY1|REGISTER3|<code>|<players>|<max>|<mode>|<level>|<host>|<public>|<password>|<server_name>|<game>|<version>
```

| Field | Rule |
| :--- | :--- |
| `code` | 1 to 32 of `A-Z`, `a-z`, `0-9`, `-`, `_`. Shared by all games, so it must be unique on the server |
| `players`, `max` | 0 to 16, and 1 to 16. `players` can't be more than `max` |
| `mode`, `level` | Same characters as `code`, up to 24 and 16 |
| `host`, `server_name` | Up to 32 and 48 bytes, with no control characters or `\|` |
| `public`, `password` | `1` or `0`. `password` only says whether there is one. Never send the password |
| `game` | The game's ID |
| `version` | The game's protocol number, 1 to 4294967295 |

Send it again every 5 seconds. A room disappears after 30 seconds without one. When the host leaves, send `PSYRELAY1|UNREGISTER|<code>`.

Hosts should prove their address first. Send `PSYRELAY1|PROVE`, and the server answers `PSYRELAY1|LIST_CHALLENGE|<token>`. Then add `|<token>` to the end of the first `REGISTER3`. A room stays proven after that, so later ones don't need it. Older servers don't answer `PROVE`, so register without a token if nothing comes back within a second.

A quarter of the rooms are kept for proven hosts. When the server or a game is full, a proven host takes the place of the quietest unproven one. A room also becomes proven when its host answers a player.

| Answer | Meaning |
| :--- | :--- |
| `REGISTERED\|<code>\|<ip>\|<port>\|<host_secret>` | Done. The address is the host's own, as the server sees it. `<host_secret>` is a 32-hex-digit token that newer hosts may send on `REGISTER3` (field 14 or 15), `HOST_PING\|<code>\|<ms>\|<host_secret>`, and `UNREGISTER\|<code>\|<host_secret>`. Once a room uses its secret, updates and closes require it (even if the host's NAT port changes); older clients keep working unchanged. |
| `TAKEN\|<code>` | Another host, or another game, has this code |
| `FULL` | The server or this game has no free rooms |
| `UNSUPPORTED_GAME\|<game>` | The server doesn't accept this game |
| `ROOM_CLOSED\|<code>` | The server admin closed this room code; it cannot re-register until reopened |
| `UPDATE_REQUIRED\|<game>\|<min_version>` | The client's protocol version is below the game's `min_protocol_version` (also returned for `MENU`) |
| `INVALID_NAME\|<code>` | A bad name or flag, or the wrong number of fields |
| `INVALID_ROOM\|<code>` | A bad player count, mode, level, game or version |
| `BLOCKED_NAME\|<code>` | The name filter refused the code, a name, the mode or the level |
| `RATE_LIMIT` | Too many messages (40 a second) or rooms from this address (8) or its /24 network (32) |

One address can try or register 20 different room codes a minute. More are answered with `RATE_LIMIT`.

Every answer starts with `PSYRELAY1|`.

### Official Releases

A game can give its release builds a private key, so that a server can tell them from copies of the game. The public keys are in [`games.json`](../games.json) and built into the server from `game_registry.h`, so a new one comes with a server update, or from the owner's `PSYNET_KEYS`. It's optional: a game without a key never sees these messages.

After `REGISTERED`, the server asks the host of a public room to sign it:

```text
server  PSYRELAY1|SIGN_ROOM|<code>|<token>|<required>
client  PSYRELAY1|SIGNATURE|<code>|<key>|<token>|<signature>
server  PSYRELAY1|SIGNED|<code>     or     PSYRELAY1|BAD_SIGNATURE|<code>
```

- `required` is `1` when this server lists only official releases of the game, and `0` when it lists every room. A build without a key can use it to tell its host why the room isn't in the list. Everything else about the room works as usual.
- `key` is the number of the key in `games.json`.
- `signature` is 128 lowercase hex digits: the Ed25519 signature (RFC 8032) of the text `PSYNET-ROOM-1|<game>|<key>|<code>|<token>`.
- The token works like the one in `LIST_CHALLENGE`, for 4 to 8 seconds, and proves the host's address too.

A signed room stays signed until it closes. The server asks again with each `REGISTER3` until then. So a host has nothing to remember: it answers each `SIGN_ROOM`, and that also covers a server that restarts, a new key, and a player who takes over the room. Servers before this don't send `SIGN_ROOM`, and list the room as always.

[`room_signature.h`](../include/psynet/room_signature.h) has both sides in C++.

## List Rooms

```text
client  PSYRELAY1|LIST3|dcote
server  PSYRELAY1|LIST_CHALLENGE|<token>
client  PSYRELAY1|LIST3|dcote|<token>
server  PSYRELAY1|LOBBY|<code>|0.0.0.0|27777|<players>|<max>|<mode>|<level>|<host>|<password>|<server_name>|<version>
server  PSYRELAY1|LIST_END|<count>
```

Answer the challenge from the same socket within 4 seconds. The server accepts a token for 4 to 8 seconds. A token matches `[0-9]{1,20}-[0-9]{1,20}`, and works only for the address and port it was sent to.

There's one `LOBBY` message per room, up to 64. The address and port are placeholders. Datagrams can be lost, so compare the number of rooms with `count`, and ignore fields you don't know after `version`.

Treat everything in a `LOBBY` message as untrusted text. Show rooms with another `version` as unavailable.

The host can also send `PSYRELAY1|HOST_PING|<code>|<ms>`, with how long the server takes to answer it (1 to 5000). The room's `LOBBY` message then ends with `|<ms>`. Add the browser's own time to the server for an estimate of the ping to that room. There's no answer.

## Players in the Menu

Shows players who are in a game's main menu to each other. Send this from one socket, about 4 times a second:

```text
client  PSYRELAY1|MENU|<game>|<version>|<name>|<state>
server  PSYRELAY1|LIST_CHALLENGE|<token>
client  PSYRELAY1|MENU|<game>|<version>|<name>|<state>|<token>
server  PSYRELAY1|MENU[|<id>|<name>|<state>]...
```

Only the first message needs the token. Each later one is answered with up to 8 others, or 6 from servers up to version 2.6: the newest ones with the same game and `version`. The newest is first, so a game that shows fewer can take the first ones. `id` stays the same while that player is there. An answer always fits in one packet.

`state` is up to the game, such as a character and a position: up to 96 of `A-Z`, `a-z`, `0-9` and `,.-_:`. Leave it empty to see others without being shown. Names the filter refuses aren't shown.

Send `PSYRELAY1|MENU_LEAVE` when leaving the menu. A player who stops sending disappears after 5 seconds. One address can have 4 players, and the server holds 256. Nothing is stored after they leave. A server that only has private rooms doesn't answer.

## Other Commands

| Command | Answer |
| :--- | :--- |
| `PING\|<game>` | `PONG\|<public_rooms>\|<total_rooms>[\|<name>[\|<motd>]]` for that game (using per-game overrides when set), or `UNSUPPORTED_GAME` |
| `GAMES` | After a challenge like `LIST3`: `GAMES\|<id>:<public>:<total>:<limit>\|...` |
| `LOOKUP3\|<game>\|<code>` | After a challenge like `LIST3`: `ROOM\|<code>\|<game>\|<version>\|<players>\|<max>\|<password>\|<mode>\|<level>\|<host>\|<server_name>[\|<host_ping_ms>]`, `NOTFOUND\|<code>`, `UNSUPPORTED_GAME\|<game>`, or `RATE_LIMIT` (missing and unlisted rooms share the 20-code/minute guess limit) |
| `STATS` | `STATS\|<uptime>\|<public>\|<total>\|<players_relayed>\|<packets>\|<max_rooms>\|<name>[\|<motd>]` for the whole server |

## Relay Frames

```text
"PSY2" | type (1 byte) | code length (1 byte) | code | connection ID (16 bytes) | payload
```

Except for the proof token on `Q`, the relay doesn't read the payload. The player picks a random connection ID and sends `Q` with no payload to open a route. For a new route, the server replies with `PSYRELAY1|LIST_CHALLENGE|<token>` until the player resends `Q` with `<token>` appended as the payload (max 64 bytes). The server verifies and strips `<token>` before forwarding the plain `Q` frame to the host. Missing, private, and public rooms all return `LIST_CHALLENGE` until the player proves its address. The host can send `K` and `D`, and the player can send `R` and `D`. Each route reaches one player.

The host sees a different connection ID than the one the player picked. The server swaps the two in both directions, so treat the ID as opaque and use the one you receive.

Nothing but `Q` reaches the host until the host has answered it. A player counts as joined once the host has sent `D` after that player's first `R` or `D`. Until then, the player can send only 16 KiB a second, and the oldest unfinished join makes room when 64 are waiting.

A route closes after 30 seconds without a frame from that player. A room holds 32 joined players, with at most 8 routes from one address. A new player from an address with 8 takes the place of one that hasn't sent anything for 12 seconds, so send something at least every 5 seconds, even while playing over a direct connection.

A room's relayed traffic is capped (2 MiB a second by default), and one player can send a quarter of it. The server can also have a cap for all rooms together. Frames over a cap are dropped. The payload can be up to 2048 bytes. If the code doesn't exist, the answer to `Q` is `PSYRELAY1|NOTFOUND|<code>`. After 20 different codes in a minute, not counting listed rooms, it's `PSYRELAY1|RATE_LIMIT` for missing and unlisted rooms alike. Repeating the last code doesn't count. Make room codes long and random, because the code is all that hides an unlisted room. If there's no route left, it's `PSYRELAY1|ROOM_BUSY|<code>`, and trying again a few seconds later can work.

Brain Tumbler's [`psynet.cpp`](https://github.com/coreydwillis/brain-tumbler/blob/main/src/net/psynet.cpp) is a working client, with encryption and the switch to a direct connection.

# Protocol

Messages are UDP datagrams to port 27779. Directory messages are UTF-8 text with fields separated by `|`, up to 512 bytes. Don't add a newline.

## Adding a Game

1. Pick an ID: 1 to 16 characters from `a-z`, `0-9`, `-` and `_`.
2. Register rooms with `REGISTER3` and list them with `LIST3`, using that ID.
3. Use your own key-exchange context or protocol check in the game's traffic. Then a player who types another game's room code is refused cleanly.
4. Ask server operators to add the ID to `PSYNET_GAMES`.

IDs in use: `psychonauts`, `dcote`.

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

| Answer | Meaning |
| :--- | :--- |
| `REGISTERED\|<code>\|<ip>\|<port>` | Done. The address is the host's own, as the server sees it |
| `TAKEN\|<code>` | Another host, or another game, has this code |
| `FULL` | The server or this game has no free rooms |
| `UNSUPPORTED_GAME\|<game>` | The server doesn't accept this game |
| `INVALID_NAME\|<code>` | A bad name or flag, or the wrong number of fields |
| `INVALID_ROOM\|<code>` | A bad player count, mode, level, game or version |
| `BLOCKED_NAME\|<code>` | The name filter refused the code or a name |
| `RATE_LIMIT` | Too many messages (40 a second) or rooms (8) from this address |

Every answer starts with `PSYRELAY1|`. A server from before game support doesn't answer `REGISTER3` or `LIST3` at all.

## List Rooms

```text
client  PSYRELAY1|LIST3|dcote
server  PSYRELAY1|LIST_CHALLENGE|<token>
client  PSYRELAY1|LIST3|dcote|<token>
server  PSYRELAY1|LOBBY|<code>|0.0.0.0|27777|<players>|<max>|<mode>|<level>|<host>|<password>|<server_name>|<version>
server  PSYRELAY1|LIST_END|<count>
```

Answer the challenge from the same socket within 3 seconds. A token matches `[0-9]{1,20}-[0-9]{1,20}` and works once. `LIST3` always challenges.

There's one `LOBBY` message per room, up to 64. The address and port are placeholders. `version` is `0` when the host didn't send one. Datagrams can be lost, so compare the number of rooms with `count`, and ignore fields you don't know after `version`.

Treat everything in a `LOBBY` message as untrusted text. Show rooms with another `version` as unavailable.

## Other Commands

| Command | Answer |
| :--- | :--- |
| `PING\|<game>` | `PONG\|<public_rooms>\|<total_rooms>[\|<name>[\|<motd>]]` for that game, or `UNSUPPORTED_GAME` |
| `GAMES` | After a challenge like `LIST3`: `GAMES\|<id>:<public>:<total>:<limit>\|...` |
| `STATS` | `STATS\|<uptime>\|<public>\|<total>\|<players_relayed>\|<packets>\|<max_rooms>\|<name>[\|<motd>]` for the whole server |

## Relay Frames

```text
"PSY2" | type (1 byte) | code length (1 byte) | code | connection ID (16 bytes) | payload
```

The relay doesn't read the payload. The player picks a random connection ID and sends `Q` with no payload to open a route. The host can send `K` and `D`, and the player can send `R` and `D`. Each route reaches one player. It closes after 30 seconds without a frame from that player, and a room holds 32. The payload can be up to 2048 bytes. If the code doesn't exist, the answer to `Q` is `PSYRELAY1|NOTFOUND|<code>`.

psycoopdx's [`psynet.cpp`](https://github.com/coreydwillis/psycoopdx/blob/main/src/net/psynet.cpp) is a working client, with encryption and the switch to a direct connection.

## Older Commands

These have no game field and mean `psychonauts`. Use `REGISTER3` and `LIST3` in new games.

| Command | Difference |
| :--- | :--- |
| `REGISTER2` | `REGISTER3` without `game` and `version`. Answers `INVALID_ROOM` if the server doesn't accept Psychonauts |
| `LIST2` | Lists Psychonauts rooms, up to 32, without `version`. Challenges only if the operator turned that on |
| `PING` | Counts Psychonauts rooms |
| `REGISTER`, `LIST`, `JOIN`, `PSYR` frames | Version 1.0, before encryption. Off unless the operator allows them |

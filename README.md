# PsyNet Server

A small UDP server that lets players host and find online games without port forwarding. One server can list rooms for several games, and each game's launcher sees only its own rooms.

[Brain Tumbler](https://github.com/coreydwillis/brain-tumbler) (Psychonauts) and [DCotE Launcher](https://github.com/coreydwillis/DCotE-Launcher) (Call of Cthulhu: Dark Corners of the Earth, from 0.7.2) use it for online rooms. The server was split out of Brain Tumbler, which was called psycoopdx then, and needs no game files.

It does three things:

- **Directory:** keeps a list of rooms for each game, with short room codes.
- **Relay:** passes encrypted game traffic between players whose routers block a direct connection.
- **STUN:** tells players their public address, so most can connect directly. This is a separate coturn container.

## Set Up a Server

You need a Linux machine with a public IPv4 address, [Docker with Compose v2](https://docs.docker.com/engine/install/), Git and Python 3. Allow inbound **UDP 27779** and **UDP 3478** over IPv4 in your provider's firewall. Nothing else needs to be open to players.

```sh
git clone https://github.com/coreydwillis/psynet-server.git
cd psynet-server
cp .env.example .env
docker compose up -d --build --wait
python3 scripts/check_psynet.py 127.0.0.1
./psynet login-message on
```

The last line shows available updates when you log in. To install one, run `psynet update`.

Then run `check_psynet.py` with your public address from another network.

## Choose the Games

Set `PSYNET_GAMES` in `.env`, then run `docker compose up -d --wait`. Applying a change restarts the directory. Running games re-register their rooms within a few seconds.

| Setting | Result |
| :--- | :--- |
| `PSYNET_GAMES=dcote` | Only DCotE |
| `PSYNET_GAMES=psychonauts, dcote` | Both, with half of `PSYNET_MAX_ROOMS` each |
| `PSYNET_GAMES=psychonauts:96, dcote:32` | Both, with their own room limits |

To add another game, add its ID to the list. The server needs no code change. An ID is up to 16 characters from `a-z`, `0-9`, `-` and `_`. The game has to send that ID, as described in the [protocol](docs/protocol.md). [Your Own Game or Version](CONTRIBUTING.md) has all the steps, for new games and for copies of one that's here.

The server refuses games that aren't listed, and won't start if the list has a mistake in it.

## More

- [Run and moderate a server](docs/admin-guide.md): updates, bans, blocked names, all settings, and moving from psycoopdx's `deploy` folder
- [Your own game or version](CONTRIBUTING.md): copying a game, adding one, and a server for it
- [Protocol](docs/protocol.md): how a game registers, lists and joins rooms
- [Optional Brain Tumbler statistics service](docs/brain-stats.md): setup and privacy considerations
- [Security](SECURITY.md): what the server protects, and what it doesn't

## Build Without Docker

```sh
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
ctest --test-dir build -C Release
./build/psynet_server --games "psychonauts, dcote"
```

Without `--games`, `psynet_server` accepts only `psychonauts`. The Docker setup accepts both games.

MIT licensed.

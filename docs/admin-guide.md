# Run and Moderate a Server

Run these commands from the `psynet-server` folder on your server.

## See What's Running

```sh
./psynet status
docker compose logs --tail 100 directory
```

`status` shows the installed version and the public rooms of each game. To check another server, run `python3 scripts/psynet_admin.py status play.example.org:27779`.

## Update

Turn on the login message once:

```sh
./psynet login-message on
```

From your next login, the server tells you when a new version is out, and you can run `psynet` from any folder. To install the new version:

```sh
psynet update
```

It shows what's new and asks before it changes anything. Then it:

1. Builds the new version while the current one keeps running.
2. Switches over, which stops online play for a few seconds.
3. Checks that the directory and STUN answer. If anything fails, it goes back to the version you had.

Your `.env`, bans and blocked names stay as they are. Only released versions are installed, and nothing is installed without you. If you changed other files in this folder, it lists them and stops.

| Command | What it does |
| :--- | :--- |
| `psynet check` | Says whether an update is available |
| `psynet update --yes` | Updates without asking |
| `psynet login-message off` | Removes the login message |

The login message adds three lines to your `~/.profile`, or to `~/.bash_profile` if you have one.

Version 2.0.0 doesn't have this command. To get it, run `git pull` and `docker compose up -d --build --wait` once.

## Move From psycoopdx's `deploy` Folder

Servers set up before this repository existed run from a checkout of psycoopdx, the old name of [Brain Tumbler](https://github.com/coreydwillis/brain-tumbler). Players keep using the same address and room codes. Online play stops for a minute or so while you switch.

1. Download the new server and build it while the old one is still running:

   ```sh
   cd ~
   git clone https://github.com/coreydwillis/psynet-server.git
   cd psynet-server
   cp .env.example .env
   docker compose build
   ```

2. Copy your bans and blocked names, if you have any. Change `~/psycoopdx` if your checkout is elsewhere. If you set `PSYNET_ADMIN_DIR`, put the same line in `.env` instead.

   ```sh
   cp ~/psycoopdx/deploy/admin/*.txt admin/
   chmod 644 admin/*.txt
   ```

   The `chmod` matters. The server runs as its own user, and older versions of the admin script created files it couldn't read.

3. Open `.env` and carry over anything you changed in the old `compose.yaml`. Setting names now start with `PSYNET_` instead of `PSYCOOP_RELAY_`.

4. Switch over. Both servers use the same ports, so the old one has to stop first.

   ```sh
   docker compose -f ~/psycoopdx/deploy/compose.yaml down
   docker compose up -d --wait
   python3 scripts/check_psynet.py 127.0.0.1
   docker compose logs directory
   ./psynet login-message on
   ```

   If you copied bans, the log says `Loaded 3 IP banlist entries`, with your number.

To go back, run `docker compose down` here, then `docker compose -f ~/psycoopdx/deploy/compose.yaml up -d`. Don't pull psycoopdx until you're happy with the new server, because newer versions no longer include that file.

## Ban Addresses and Block Names

Changes apply within 5 seconds, with no restart. They cover every game on the server.

```sh
python3 scripts/psynet_admin.py ban-ip 203.0.113.42 "room spam"
python3 scripts/psynet_admin.py ban-ip 203.0.113.0/24 "same person, new address"
python3 scripts/psynet_admin.py unban-ip 203.0.113.42
python3 scripts/psynet_admin.py block-name badword
python3 scripts/psynet_admin.py unblock-name badword
python3 scripts/psynet_admin.py close-room ABCD "spam"
python3 scripts/psynet_admin.py reopen-room ABCD
python3 scripts/psynet_admin.py list
```

You can also edit `admin/banned-ips.txt`, `admin/blocked-names.txt`, and `admin/closed-rooms.txt`, one entry per line. When `--banlist` is set without `--closed-rooms` (or `PSYNET_CLOSED_ROOMS`), the server watches `closed-rooms.txt` in the same directory. The server must be able to read them, so keep them at mode 644. Anything after `#` in the ban list and closed-rooms list is a note. The ban list takes IPv4 addresses and ranges from `/8` to `/32`, up to 20,000 addresses and 1,000 ranges. The log says how many lines it skipped, and says so if it can't use the file. A ban also closes the rooms and connections that address has open. Closing a room removes it immediately and blocks that code from re-registering until it is reopened. The blocked names add to a built-in list. Git ignores these files, since they can hold player addresses.

## List Only Official Releases

Anyone can copy a game that's open source, change it, and forget to give it its own ID or server. Its rooms then show up in your list, and nobody there can play in them. For a game with a key in [`games.json`](../games.json), your server can leave those out:

```sh
PSYNET_OFFICIAL_ONLY=psychonauts
```

- Rooms from other builds still open, and friends join them by code. They just aren't in the list, and the game tells the host why.
- Releases from before the game had a key disappear from the list too, until their players update. Before you turn it on, open a public room with the newest release and look for `A psychonauts room is from an official release` in `docker compose logs directory`.
- The server won't start if the game has no key, because its list would always be empty.
- To turn it off, empty the setting and run `docker compose up -d --wait`. Rooms are back within a few seconds.

The keys come with the server, so changing `games.json` on yours does nothing. `PSYNET_KEYS=mygame:1:<public key>` adds one: for a game that isn't in the list, or a new key before you update.

## Settings

Set these in `.env`, then run `docker compose up -d --wait`.

| Setting | Default in Docker | Purpose |
| :--- | :--- | :--- |
| `PSYNET_GAMES` | `psychonauts, dcote` | Accepted games, each with an optional room limit |
| `PSYNET_OFFICIAL_ONLY` | none | Games whose list only shows rooms from [official releases](#list-only-official-releases) |
| `PSYNET_KEYS` | none | More public keys for that, as `game:number:key` with commas between them |
| `PSYNET_MAX_ROOMS` | `128` | Rooms for all games together, up to 1024 |
| `PSYNET_RELAY_ROOM_KBPS` | `2048` | Relayed traffic one room may use, in KiB a second |
| `PSYNET_RELAY_RATE_LIMIT` | `400` | Relay messages a second from one player's address, and from a host to each player. Up to 100000 |
| `PSYNET_RELAY_TOTAL_KBPS` | `65536` | Relayed traffic for all rooms together, in KiB a second. Lower it if your provider charges for traffic |
| `PSYNET_NAME` | `PsyNet 2 Community` | Server name shown to players |
| `PSYNET_MOTD` | none | Message shown to players |
| `PSYNET_NAME_<game>` | falls back to `PSYNET_NAME` | Per-game display name returned by `PING\|<game>` (e.g. `PSYNET_NAME_dcote`). `compose.yaml` forwards `psychonauts` and `dcote`; for custom game IDs in Docker, add them in `compose.override.yaml` |
| `PSYNET_MOTD_<game>` | falls back to `PSYNET_MOTD` | Per-game message of the day returned by `PING\|<game>` (e.g. `PSYNET_MOTD_dcote`). Forwarded in `compose.yaml` for `psychonauts` and `dcote` |
| `PSYNET_PRIVATE_ONLY` | `0` | `1` hides every room from the lists |
| `PSYNET_ADMIN_DIR` | `./admin` | Folder with the ban and name lists |

`psynet_server` also reads `PSYNET_PORT`, `PSYNET_HTTP_PORT`, `PSYNET_HTTP_BIND`, `PSYNET_BANLIST`, `PSYNET_BLOCKLIST` and `PSYNET_STATUS_JSON`. Run it with `--help` for its flags. `PSYNET_RELAY_TOTAL_KBPS` has no flag. On/off settings also take `true`, `yes`, `false` and `no`. The server doesn't start with an unknown flag, a number out of range or any other on/off value, and says which.

`--config` reads `port`, `http_port`, `http_bind`, `name` (or `server_name`), `games`, `official_only`, `keys`, `motd`, `name_<game>`, `motd_<game>`, `max_rooms`, `private_only`, `relay_room_kbps`, `relay_rate_limit`, `blocklist`, `banlist` and `status_json` from a file, one `key = value` a line. It ignores any other key. Environment variables and flags override the file.

Without Docker, `PSYNET_GAMES` defaults to `psychonauts` and `PSYNET_MAX_ROOMS` to 256.

`PSYNET_STATUS_JSON` writes a status file for dashboards every 5 seconds. It includes totals for each game, and the game and version of each public room, and whether it proved to be an official release.

## HTTP Status and Prometheus Metrics

Set `--http-port` (or `PSYNET_HTTP_PORT`) to expose a lightweight HTTP/1.1 endpoint, bound to `127.0.0.1` by default (`--http-bind` / `PSYNET_HTTP_BIND` to override):

- `GET /status` (or `/status.json`, `/`) — live status JSON (same schema as `PSYNET_STATUS_JSON`)
- `GET /metrics` — Prometheus text exposition (`psynet_rooms_public`, `psynet_rooms_total`, `psynet_rooms_official`, `psynet_players_in_rooms`, `psynet_relayed_routes`, `psynet_relayed_packets_total`, `psynet_relayed_bytes_total`, `psynet_drops_total{reason=...}`, ban/blocklist counts)
- `GET /healthz` — returns `200 OK` (`ok`)

Keep `--http-bind` on `127.0.0.1` (or behind a reverse proxy / private network) when exposing metrics. `compose.yaml` leaves the endpoint off and doesn't publish its port. To use it with Docker, add the setting and a port that only this machine can reach, such as `127.0.0.1:9100:9100/tcp`, in `compose.override.yaml`.

## Connection Tracking on Busy Servers

Linux tracks every UDP source address and port that passes through Docker's published ports in the kernel `nf_conntrack` table. Under a spoofed-source UDP flood or heavy traffic, a full table causes the host to drop new packets for every service on the machine before `psynet_server` ever sees them.

Check current usage and the configured limit:

```sh
cat /proc/sys/net/netfilter/nf_conntrack_count
cat /proc/sys/net/netfilter/nf_conntrack_max
```

To raise the limit persistently (for example to 262,144 entries, which uses roughly 80 MiB of kernel RAM at full capacity):

```sh
printf 'net.netfilter.nf_conntrack_max = 262144\n' | sudo tee /etc/sysctl.d/99-psynet-conntrack.conf
sudo sysctl --system
```

On very busy hosts, you can also shorten UDP conntrack timeouts (`net.netfilter.nf_conntrack_udp_timeout`) or run the server outside Docker NAT (`network_mode: host` or the systemd unit in `deploy/psynet.service`) with `iptables`/`nftables` `NOTRACK` rules for UDP ports `27779` and `3478` so spoofed UDP packets do not allocate conntrack state at all.

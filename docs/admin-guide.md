# Run and Moderate a Server

Run these commands from the `psynet-server` folder on your server.

## See What's Running

```sh
python3 scripts/psynet_admin.py status
docker compose logs --tail 100 directory
```

`status` shows the public rooms of each game. Add an address to check another server: `status play.example.org:27779`.

## Update

```sh
git pull
docker compose up -d --build --wait
python3 scripts/check_psynet.py 127.0.0.1
```

## Move From psycoopdx's `deploy` Folder

Servers set up before this repository existed run from a psycoopdx checkout. Players keep using the same address and room codes. Online play stops for a minute or so while you switch.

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
   ```

   If you copied bans, the log says `Loaded 3 IP banlist entries`, with your number.

To go back, run `docker compose down` here, then `docker compose -f ~/psycoopdx/deploy/compose.yaml up -d`. Don't pull psycoopdx until you're happy with the new server, because newer versions no longer include that file.

## Ban Addresses and Block Names

Changes apply within 5 seconds, with no restart. They cover every game on the server.

```sh
python3 scripts/psynet_admin.py ban-ip 203.0.113.42 "room spam"
python3 scripts/psynet_admin.py unban-ip 203.0.113.42
python3 scripts/psynet_admin.py block-name badword
python3 scripts/psynet_admin.py list
```

You can also edit `admin/banned-ips.txt` and `admin/blocked-names.txt`, one entry per line. The server must be able to read them, so keep them at mode 644. Anything after `#` in the ban list is a note. The blocked names add to a built-in list. Git ignores both files, since they can hold player addresses.

## Settings

Set these in `.env`, then run `docker compose up -d --wait`.

| Setting | Default | Purpose |
| :--- | :--- | :--- |
| `PSYNET_GAMES` | `psychonauts, dcote` | Accepted games, each with an optional room limit |
| `PSYNET_MAX_ROOMS` | `128` | Rooms for all games together, up to 1024 |
| `PSYNET_NAME`, `PSYNET_MOTD` | | Name and message shown to players |
| `PSYNET_REQUIRE_LIST_PROOF` | `0` | `1` also challenges the older `LIST2` and `LIST` commands |
| `PSYNET_PRIVATE_ONLY` | `0` | `1` hides every room from the lists |
| `PSYNET_ADMIN_DIR` | `./admin` | Folder with the ban and name lists |

`psynet_server` also reads `PSYNET_PORT`, `PSYNET_BANLIST`, `PSYNET_BLOCKLIST`, `PSYNET_STATUS_JSON` and `PSYNET_ALLOW_LEGACY`. Run it with `--help` for the same settings as flags. The old `PSYCOOP_RELAY_` names still work.

`PSYNET_STATUS_JSON` writes a status file for dashboards every 5 seconds. It includes totals for each game, and the game and version of each public room.

Leave `PSYNET_ALLOW_LEGACY` off on a public server. It's for Psychonauts clients older than PsyNet 2, and it shows hosts' addresses in the room list.

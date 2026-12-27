# Your Own Game or Version

For anyone who copies a game that uses PsyNet, adds online rooms to another game, or runs a server for either.

| You want to | Go to |
| :--- | :--- |
| Change Brain Tumbler or another game here and share your build | [Copy a Game](#copy-a-game) |
| List rooms for a game that isn't here yet | [Add a Game](#add-a-game) |
| Have a server that you decide about | [Run Your Own Server](#run-your-own-server) |

**On the community server:** playing Psychonauts or Dark Corners of the Earth with your own build is fine, as long as it can play with the released version. Another game, or a version that can't play with the released one, belongs on your own server until it's [added here](#add-a-game). Its rooms would only be in the way of players who can't join them.

## Copy a Game

Change these before you give a build to anyone:

1. **The server address:** use your own server. A copy keeps using the original's until you change it.
2. **The game ID:** pick a new one if your version is a different game, or can't play with the original. Rooms with another ID never show up in the original's list.
3. **The protocol number:** raise it every time you change what players send each other, so that only matching versions play together. With the original's ID that isn't enough, because the original will use that number one day too. So a version with other messages needs its own ID, and can start its numbers at 1.
4. **Where it looks for updates:** otherwise your players get offered the original.
5. **The name, the icon and the Discord application:** so players and Discord can tell the two apart.

Where to find them:

- **Brain Tumbler:** [Making Your Own Version](https://github.com/coreydwillis/brain-tumbler/blob/main/CONTRIBUTING.md#making-your-own-version)
- **DCotE Launcher:** search its [source](https://github.com/coreydwillis/DCotE-Launcher) for `"dcote"`, `MP_VERSION`, `27779` and `coreydwillis/DCotE-Launcher`

## Add a Game

### Try It First

You don't need a pull request for this, only [your own server](#run-your-own-server).

1. Pick an ID: 1 to 16 characters from `a-z`, `0-9`, `-` and `_`, that isn't in [`games.json`](games.json).
2. Add it to `PSYNET_GAMES` on your server. The log warns that the ID isn't known, and the server accepts it anyway.
3. Let your game [register](docs/protocol.md#register-a-room), [list](docs/protocol.md#list-rooms) and [join](docs/protocol.md#relay-frames) rooms with that ID.
4. Encrypt what players send each other, and start with a key exchange or a first message that only your game knows. The relay passes traffic on without reading it, and room codes are shared by all games. A player who types another game's code has to be refused cleanly.

### Open a Pull Request

It should have:

- [ ] An entry in [`games.json`](games.json), with the ID, the name, the protocol numbers and the project's page
- [ ] The same entry in [`include/psynet/game_registry.h`](include/psynet/game_registry.h), with the number of games in `kKnownGames` raised by one. A check compares the two files
- [ ] A line in the [README](README.md) with a link to the game
- [ ] A few words on how to try it, and how your game refuses a player from another one

You don't have to write a test. The server's tests make a room for each game in the registry. They check that it's accepted where the game is turned on, refused where it isn't, and never listed for another game.

[Start the pull request with this form](https://github.com/coreydwillis/psynet-server/compare?expand=1&template=new-game.md), or copy the list above.

**Merging it doesn't turn the game on anywhere.** Each server's owner picks games with `PSYNET_GAMES`, and the default list stays as it is.

### Give Your Releases a Key

Optional, and useful once others copy your game. Your release builds hold a private key, and a server that has your public key can list only rooms from those builds. Copies still play by room code.

It's there for accidents. A key inside a released app can be dug out by someone who wants it, so don't use it for anything else.

1. Teach your game to answer [`SIGN_ROOM`](docs/protocol.md#official-releases). A build without a key does nothing, except tell its host why the room isn't listed when `required` is `1`.
2. Make the pair. It needs Python, and [GitHub's `gh`](https://cli.github.com) if you have it:

   ```sh
   python scripts/make_game_key.py yourgame --repo you/yourgame
   ```

   The private key goes into the secret `PSYNET_RELEASE_KEY` of your repository, as `<number>:<64 hex digits>`, and is never shown. The public key is printed.
3. Let only your release workflow use the secret, in the one step that puts it into the build. Pull requests from forks don't get secrets, and nothing should print it or keep it in a cache.
4. Add the public key to `games.json` and `include/psynet/game_registry.h`, in a pull request here.
5. Publish a release with the key. Server owners can [turn the check on](docs/admin-guide.md#list-only-official-releases) once most players have it.

**To replace a key,** make one with `--number 2` and add it beside the first. Take the old one out only when `min_protocol_version` leaves out every release that has it. If a key is being misused and can't wait, take it out sooner: older releases then still play by code, off the list.

## Run Your Own Server

You need a Linux machine with a public IPv4 address, Docker, Git and Python 3, and UDP 27779 and 3478 open. The [README](README.md#set-up-a-server) has the details.

```sh
git clone https://github.com/coreydwillis/psynet-server.git
cd psynet-server
cp .env.example .env
```

Set your game in `.env`. Several go on one line with commas:

```sh
PSYNET_GAMES=yourgame
```

Start it and check it, here and then from another network with your public address:

```sh
docker compose up -d --build --wait
python3 scripts/check_psynet.py 127.0.0.1 --game yourgame
```

Then point your game at `your-address:27779`. The [admin guide](docs/admin-guide.md) covers updates, bans and every setting.

## Change the Server Itself

```sh
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

Released games can't be changed, so messages they send have to keep working. New messages and answers go in [`docs/protocol.md`](docs/protocol.md), with a test. Report security problems [privately](SECURITY.md#report-a-problem).

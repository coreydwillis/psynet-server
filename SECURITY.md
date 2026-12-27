# Security

## Report a Problem

Please don't open a public issue. Use **Security > Advisories > Report a vulnerability** on this repository.

## What the Server Does

- Accepts only the games in `PSYNET_GAMES`, and limits the rooms of each game, each address and the whole server.
- Listens on IPv4 only in Docker, so every player counts under their own address.
- Lets only the address that created a room change or remove it. A room can't move to another game.
- Passes a player's traffic to a host only after the host has answered that player, so the relay can't be pointed at someone who isn't hosting. Unfinished joins can't fill a room, and one player can't use all of its traffic.
- Never puts a host's address in a PsyNet 2 room list.
- Sends a `LIST3` or `GAMES` answer only after the asker proves it can receive at its address. It also caps how much the directory sends per second, so it's a poor tool for flooding others.
- Keeps places for hosts that proved they receive at their address, so rooms nobody hosts can't use them all up. Today's games don't prove it until a player joins.
- Limits messages per address, checks every field, and filters names.
- Limits how many rooms one address or /24 network can hold, how many join slots in a room one address can take, and how much relayed traffic one room can use.
- Uses a fixed amount of memory for limits and challenges, so a flood from many addresses can't fill them up and lock others out.
- Gives short answers, challenges, server details and room lists separate shares of what it may send each second, and every address its own share, so a rush of one kind doesn't stop the others.
- Runs in Docker as an ordinary user, with a read-only file system and no extra privileges.

## Updates

`psynet update` installs the newest version tag from the GitHub repository this folder was cloned from, over HTTPS, and only when you run it. It refuses a rewritten history. Tags aren't signed, so your server trusts whoever can push to that repository. If you run your own copy, protect its `main` branch and `v*` tags.

## What It Doesn't Do

- **A game ID isn't a login.** It sorts rooms; it doesn't prove which program sent them. Anyone can write a client that uses a listed ID, so each game must check what it receives.
- **`PSYNET_OFFICIAL_ONLY` stops accidents, not people who try.** The private key is inside every release of a game, so someone who wants it can dig it out. It keeps out copies whose makers forgot to change the ID or the server. A game must never use that key for anything else, such as updates, and has to be able to replace it.
- **Unlisted rooms aren't locked.** Anyone with the room code can try to join. The server slows down guessing, but short codes can still be found. Games need a password for private rooms.
- **The operator sees some data.** Room details and player addresses are visible to whoever runs the server. Game traffic is encrypted by the games, but players trust the server to deliver the right host key.

---
title: Home
description: "A small server that lets players host and find online games without port forwarding. One server can list rooms for several games."
---

<div class="hero">
  <div class="hero-header">
    <img class="hero-icon" src="{{ site.icon | relative_url }}" alt="PsyNet Server icon">
    <div>
      <span class="hero-badge">Docker / Linux / MIT</span>
      <h1>PsyNet Server</h1>
    </div>
  </div>
  <p class="hero-lead">Lets players host and find online games without port forwarding. One server can list rooms for several games, and each game sees only its own.</p>
  <div class="hero-actions">
    <a class="btn btn-primary" href="#set-up-a-server">Set Up a Server</a>
    <a class="btn btn-secondary" href="{{ '/docs/admin-guide.html' | relative_url }}">Run &amp; Moderate</a>
    <a class="btn btn-secondary" href="{{ '/docs/protocol.html' | relative_url }}">Protocol</a>
  </div>

</div>

## What It Does

| Part | Job | Port |
| :--- | :--- | :--- |
| Directory | Lists public rooms for each game and hands out short room codes | UDP 27779 |
| Relay | Passes encrypted game traffic when two players can't connect directly | UDP 27779 |
| STUN | Tells players their public address, so most can connect directly | UDP 3478 |

[Brain Tumbler](https://coreydwillis.github.io/brain-tumbler/) and the [Dark Corners of the Earth Launcher](https://coreydwillis.github.io/DCotE-Launcher/) (from 0.7.2) use it for online rooms. You don't need a server of your own to play, because both use a community server by default.

## Set Up a Server

You need a Linux machine with a public IPv4 address, [Docker with Compose v2](https://docs.docker.com/engine/install/), Git and Python 3. Allow inbound **UDP 27779** and **UDP 3478** in your provider's firewall.

```sh
git clone https://github.com/coreydwillis/psynet-server.git
cd psynet-server
cp .env.example .env
docker compose up -d --build --wait
python3 scripts/check_psynet.py 127.0.0.1
./psynet login-message on
```

Then run `check_psynet.py` with your public address from another network.

## Choose the Games

Set `PSYNET_GAMES` in `.env`, then run `docker compose up -d --wait`.

| Setting | Result |
| :--- | :--- |
| `PSYNET_GAMES=psychonauts` | Only Psychonauts |
| `PSYNET_GAMES=psychonauts, dcote` | Both games, with half the rooms each |
| `PSYNET_GAMES=psychonauts:96, dcote:32` | Both games, with their own room limits |

## Update It

When you log in, the server tells you if there's a new version. To install it:

```sh
psynet update
```

It shows what's new and asks first. If the new version doesn't start properly, it goes back to the one you had.

## Add Another Game

Pick a short ID, send it with each room, and add it to `PSYNET_GAMES`. The server needs no code change. The [protocol](docs/protocol.md) has every message, and [Your Own Game or Version](CONTRIBUTING.md) has all the steps, also for copies of a game that's here.

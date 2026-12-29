# Optional Brain Tumbler statistics service

This standalone Python service is an initial implementation for Brain Tumbler's
persistent profiles and leaderboards. It is disabled by default and has no
dependency on the PsyNet relay. The relay and gameplay continue if this service
is unavailable. The game client still needs to integrate the API before players
can use it.

## Run locally

Use Python 3 with SQLite support. Supply a writable database path and keep the
room keys in the operator's secret store. Do not put keys in source control or
ship them in a game client.

    python -m stats_service.server --database /private/path/brain-stats.sqlite

The service binds to 127.0.0.1:8088 by default. Set
BRAIN_STATS_ROOM_KEYS to a JSON object mapping approved room IDs to independent,
random secrets of at least 32 characters. An empty mapping permits no reports.
Only official room operators should hold these secrets. Place the service behind
a TLS reverse proxy with request-size, connection and rate limits before any
public deployment. Restrict database permissions and make regular, tested SQLite
backups. The standard-library HTTP server is intended for a trusted local proxy.

## API

- POST /profiles with JSON name, consent set to true, and optional public
  boolean (defaults to false). The response contains an opaque ID and a secret
  bearer token shown once. Store the token securely on the player's computer.
- GET /profile with Authorization: Bearer followed by the token returns the
  player's name, visibility and totals by mode.
- PATCH /profile with the same authorization accepts name and public.
- DELETE /profile with the same authorization deletes the profile and its
  participation records. Aggregate round metadata remains.
- POST /rounds accepts an authorized room's bearer secret and JSON containing
  room, id, mode, ruleset, duration in seconds, completed and ranked set to
  true, and participants as an array of objects with id, seconds and won.
  Each ID is the player's public profile ID, never their secret token.
  Repeating a room and round ID does not change the stored result. Only
  completed, ranked rounds from configured rooms should be submitted.
- GET /leaderboard lists boards. Add mode and ruleset query parameters to
  display a board, and optionally days from 1 to 365 for a recent view.
  GET /leaderboard.json offers the same data in JSON.

Room operators are trusted to report accurate results and include only players
who explicitly opted in. A room key authenticates the operator, not individual
results. Profile IDs are random pseudonyms and can be shared with an authorized
room for reporting. Names are not unique or verified. Public boards include
only profiles whose owners opted into public visibility. Tokens are stored as
SHA-256 hashes. Losing a token prevents access to that profile.

## Privacy and rollout

The service stores the profile name, random ID, token hash, visibility, creation
time, room and round IDs, mode, ruleset, duration, completion time and each
participant's active seconds and win flag. It does not require addresses or
real names. Request logging is disabled in the application. A reverse proxy may
log addresses, so operators must configure its logs and retention separately.

Before public rollout, update the project's public privacy notice, define
retention and backup deletion procedures, review abuse controls and provide
in-game consent, visibility and deletion controls. Reports must exclude
lobby, loading, spectators, extended idle time, practice and aborted rounds.
Use distinct ruleset identifiers when settings affect comparability.

Run offline tests with python -m unittest discover -s tests -p test_stats_service.py.

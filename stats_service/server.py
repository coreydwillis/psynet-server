"""HTTP front end for a separately operated, opt-in stats service."""
import argparse
import html
import json
import os
import sqlite3
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlencode, urlsplit

from .store import StatsStore, authorized_room


def handler_for(store, room_keys):
    class Handler(BaseHTTPRequestHandler):
        server_version = "BrainStats"

        def log_message(self, *_):
            pass  # URLs and credentials must not enter the default request log.

        def respond(self, status, data, content_type="application/json"):
            body = (json.dumps(data, ensure_ascii=False).encode("utf-8")
                    if content_type == "application/json" else data.encode("utf-8"))
            self.send_response(status)
            self.send_header("Content-Type", content_type + "; charset=utf-8")
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Cache-Control", "no-store")
            self.send_header("X-Content-Type-Options", "nosniff")
            self.send_header("Content-Security-Policy", "default-src 'none'; style-src 'unsafe-inline'")
            self.end_headers()
            self.wfile.write(body)

        def bearer(self):
            value = self.headers.get("Authorization", "")
            return value[7:] if value.startswith("Bearer ") else ""

        def json_body(self):
            if self.headers.get("Transfer-Encoding"):
                raise ValueError("Unsupported transfer encoding")
            length = int(self.headers.get("Content-Length", "0"))
            if not 0 < length <= 32768:
                raise ValueError("Invalid request size")
            data = json.loads(self.rfile.read(length))
            if not isinstance(data, dict):
                raise ValueError("Expected an object")
            return data

        def profile_id(self):
            profile = store.authenticate(self.bearer())
            if not profile:
                self.respond(401, {"error": "Authentication required"})
            return profile

        def do_POST(self):
            try:
                path = urlsplit(self.path).path
                if path == "/profiles":
                    data = self.json_body()
                    self.respond(201, store.create_profile(data.get("name"), data.get("consent"), data.get("public", False)))
                elif path == "/rounds":
                    data = self.json_body()
                    room = data.get("room")
                    if not authorized_room(room_keys, room, self.bearer()):
                        self.respond(401, {"error": "Authorized room required"})
                        return
                    if data.get("completed") is not True or data.get("ranked") is not True:
                        raise ValueError("Only completed ranked rounds are accepted")
                    inserted = store.submit_round(room, data.get("id"), data.get("mode"), data.get("ruleset"),
                                                  data.get("duration"), data.get("participants"))
                    self.respond(201 if inserted else 200, {"recorded": inserted})
                else:
                    self.respond(404, {"error": "Not found"})
            except (ValueError, TypeError, UnicodeError):
                self.respond(400, {"error": "Invalid request"})
            except sqlite3.Error:
                self.respond(503, {"error": "Storage unavailable"})

        def do_GET(self):
            try:
                url = urlsplit(self.path)
                if url.path == "/profile":
                    profile = self.profile_id()
                    if profile:
                        result = store.profile(profile)
                        self.respond(200 if result else 404, result or {"error": "Not found"})
                elif url.path in ("/leaderboard", "/leaderboard.json"):
                    query = parse_qs(url.query)
                    mode, ruleset = query.get("mode", [""])[0], query.get("ruleset", [""])[0]
                    if not mode and not ruleset:
                        boards = store.boards()
                        if url.path.endswith(".json"):
                            self.respond(200, {"boards": boards})
                        else:
                            links = "".join('<li><a href="/leaderboard?' + html.escape(urlencode(board), quote=True) +
                                            '">' + html.escape(board["mode"] + " / " + board["ruleset"]) + "</a></li>"
                                            for board in boards)
                            self.respond(200, "<!doctype html><meta charset=utf-8><title>Brain Tumbler leaderboards</title>"
                                         "<h1>Leaderboards</h1><ul>" + links + "</ul>", "text/html")
                        return
                    days = int(query["days"][0]) if "days" in query else None
                    rows = store.leaderboard(mode, ruleset, days)
                    if url.path.endswith(".json"):
                        self.respond(200, {"mode": mode, "ruleset": ruleset, "days": days, "players": rows})
                    else:
                        title = html.escape(mode + " / " + ruleset)
                        items = "".join("<tr><td>" + html.escape(r["name"]) + " <small>#" + r["id"][:8] + "</small></td><td>" + str(r["wins"]) +
                                        "</td><td>" + str(r["rounds"]) + "</td></tr>" for r in rows)
                        self.respond(200, "<!doctype html><meta charset=utf-8><title>Brain Tumbler leaderboard</title>"
                                     "<h1>" + title + "</h1><p>" +
                                     ('<a href="/leaderboard?' + html.escape(urlencode({"mode": mode, "ruleset": ruleset, "days": 30}), quote=True) +
                                      '">Last 30 days</a>' if days is None else
                                      '<a href="/leaderboard?' + html.escape(urlencode({"mode": mode, "ruleset": ruleset}), quote=True) +
                                      '">All time</a>') + "</p><table><tr><th>Player</th><th>Wins</th>"
                                     "<th>Rounds</th></tr>" + items + "</table>", "text/html")
                else:
                    self.respond(404, {"error": "Not found"})
            except (ValueError, TypeError, UnicodeError):
                self.respond(400, {"error": "Invalid request"})
            except sqlite3.Error:
                self.respond(503, {"error": "Storage unavailable"})

        def do_PATCH(self):
            if urlsplit(self.path).path != "/profile":
                self.respond(404, {"error": "Not found"})
                return
            try:
                profile = self.profile_id()
                if not profile:
                    return
                data = self.json_body()
                updated = store.update_profile(profile, data.get("name"), data.get("public"))
                self.respond(200 if updated else 404, {"updated": updated})
            except (ValueError, TypeError, UnicodeError):
                self.respond(400, {"error": "Invalid request"})
            except sqlite3.Error:
                self.respond(503, {"error": "Storage unavailable"})

        def do_DELETE(self):
            if urlsplit(self.path).path != "/profile":
                self.respond(404, {"error": "Not found"})
                return
            try:
                profile = self.profile_id()
                if profile:
                    self.respond(200, {"deleted": store.delete_profile(profile)})
            except sqlite3.Error:
                self.respond(503, {"error": "Storage unavailable"})

    return Handler


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--database", required=True)
    parser.add_argument("--bind", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=8088)
    args = parser.parse_args()
    keys = json.loads(os.environ.get("BRAIN_STATS_ROOM_KEYS", "{}"))
    if not isinstance(keys, dict) or any(not isinstance(k, str) or not isinstance(v, str) or len(v) < 32
                                         for k, v in keys.items()):
        parser.error("BRAIN_STATS_ROOM_KEYS must map room IDs to secrets of at least 32 characters")
    server = ThreadingHTTPServer((args.bind, args.port), handler_for(StatsStore(args.database), keys))
    try:
        server.serve_forever()
    finally:
        server.server_close()


if __name__ == "__main__":
    main()

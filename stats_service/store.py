"""Opt-in Brain Tumbler statistics storage. The relay does not depend on this module."""
import hashlib
import hmac
import re
import secrets
import sqlite3
import time
from contextlib import contextmanager

IDENTIFIER = re.compile(r"[a-zA-Z0-9_.-]{1,80}\Z")


def identifier(value):
    if not isinstance(value, str) or not IDENTIFIER.fullmatch(value):
        raise ValueError("Invalid identifier")
    return value


def display_name(value):
    if not isinstance(value, str) or not 1 <= len(value.strip()) <= 40 or not value.isprintable():
        raise ValueError("Invalid display name")
    return value.strip()


def token_hash(token):
    return hashlib.sha256(token.encode("utf-8")).hexdigest()


class StatsStore:
    def __init__(self, path):
        self.path = str(path)
        with self.connection() as db:
            db.executescript("""
                CREATE TABLE IF NOT EXISTS profiles (
                    id TEXT PRIMARY KEY, token_hash TEXT UNIQUE NOT NULL,
                    name TEXT NOT NULL, public INTEGER NOT NULL DEFAULT 0,
                    created INTEGER NOT NULL
                );
                CREATE TABLE IF NOT EXISTS rounds (
                    id INTEGER PRIMARY KEY, room TEXT NOT NULL, external_id TEXT NOT NULL,
                    mode TEXT NOT NULL, ruleset TEXT NOT NULL, duration INTEGER NOT NULL,
                    ended INTEGER NOT NULL, UNIQUE(room, external_id)
                );
                CREATE TABLE IF NOT EXISTS participation (
                    round_id INTEGER NOT NULL REFERENCES rounds(id) ON DELETE CASCADE,
                    profile_id TEXT NOT NULL REFERENCES profiles(id) ON DELETE CASCADE,
                    seconds INTEGER NOT NULL, won INTEGER NOT NULL,
                    PRIMARY KEY(round_id, profile_id)
                );
                CREATE INDEX IF NOT EXISTS participation_profile ON participation(profile_id);
                CREATE INDEX IF NOT EXISTS rounds_board ON rounds(mode, ruleset, ended);
            """)

    @contextmanager
    def connection(self):
        db = sqlite3.connect(self.path, timeout=10)
        db.row_factory = sqlite3.Row
        db.execute("PRAGMA foreign_keys=ON")
        try:
            with db:
                yield db
        finally:
            db.close()

    def create_profile(self, name, consent, public=False):
        if consent is not True or type(public) is not bool:
            raise ValueError("Explicit consent is required")
        name = display_name(name)
        profile, token = secrets.token_hex(16), secrets.token_urlsafe(32)
        with self.connection() as db:
            db.execute("INSERT INTO profiles VALUES (?, ?, ?, ?, ?)",
                       (profile, token_hash(token), name, int(public), int(time.time())))
        return {"id": profile, "token": token, "name": name, "public": public}

    def authenticate(self, token):
        if not isinstance(token, str) or not token or len(token) > 256:
            return None
        with self.connection() as db:
            row = db.execute("SELECT id FROM profiles WHERE token_hash=?", (token_hash(token),)).fetchone()
        return row["id"] if row else None

    def update_profile(self, profile, name, public):
        name = display_name(name)
        if type(public) is not bool:
            raise ValueError("Invalid visibility")
        with self.connection() as db:
            return db.execute("UPDATE profiles SET name=?, public=? WHERE id=?",
                              (name, int(public), profile)).rowcount == 1

    def delete_profile(self, profile):
        with self.connection() as db:
            return db.execute("DELETE FROM profiles WHERE id=?", (profile,)).rowcount == 1

    def profile(self, profile):
        with self.connection() as db:
            row = db.execute("SELECT id, name, public FROM profiles WHERE id=?", (profile,)).fetchone()
            if not row:
                return None
            modes = db.execute("""
                SELECT r.mode, COUNT(*) AS rounds, SUM(p.won) AS wins, SUM(p.seconds) AS seconds
                FROM participation p JOIN rounds r ON r.id=p.round_id
                WHERE p.profile_id=? GROUP BY r.mode ORDER BY r.mode
            """, (profile,)).fetchall()
        return {"id": row["id"], "name": row["name"], "public": bool(row["public"]),
                "modes": [dict(m) for m in modes]}

    def submit_round(self, room, external_id, mode, ruleset, duration, participants):
        room, external_id, mode, ruleset = map(identifier, (room, external_id, mode, ruleset))
        if type(duration) is not int or not 1 <= duration <= 86400:
            raise ValueError("Invalid duration")
        if not isinstance(participants, list) or not 1 <= len(participants) <= 32:
            raise ValueError("Invalid participants")
        entries, seen = [], set()
        for p in participants:
            if not isinstance(p, dict):
                raise ValueError("Invalid participant")
            profile = identifier(p.get("id"))
            seconds, won = p.get("seconds"), p.get("won")
            if profile in seen or type(seconds) is not int or not 0 <= seconds <= duration or type(won) is not bool:
                raise ValueError("Invalid participant")
            seen.add(profile)
            entries.append((profile, seconds, int(won)))
        with self.connection() as db:
            # A retried round never mutates its original result.
            db.execute("BEGIN IMMEDIATE")
            if db.execute("SELECT 1 FROM rounds WHERE room=? AND external_id=?", (room, external_id)).fetchone():
                return False
            if any(not db.execute("SELECT 1 FROM profiles WHERE id=?", (p[0],)).fetchone() for p in entries):
                raise ValueError("Unknown profile")
            cur = db.execute("INSERT INTO rounds(room, external_id, mode, ruleset, duration, ended) VALUES(?,?,?,?,?,?)",
                             (room, external_id, mode, ruleset, duration, int(time.time())))
            db.executemany("INSERT INTO participation VALUES(?,?,?,?)",
                           [(cur.lastrowid, *p) for p in entries])
        return True

    def boards(self):
        with self.connection() as db:
            return [dict(row) for row in db.execute("""
                SELECT DISTINCT mode, ruleset FROM rounds ORDER BY mode, ruleset
            """)]

    def leaderboard(self, mode, ruleset, recent_days=None, limit=50):
        mode, ruleset = identifier(mode), identifier(ruleset)
        if recent_days is not None and (type(recent_days) is not int or not 1 <= recent_days <= 365):
            raise ValueError("Invalid period")
        cutoff = int(time.time()) - recent_days * 86400 if recent_days else 0
        limit = max(1, min(int(limit), 100))
        with self.connection() as db:
            rows = db.execute("""
                SELECT f.id, f.name, COUNT(*) AS rounds, SUM(p.won) AS wins
                FROM participation p JOIN rounds r ON r.id=p.round_id
                JOIN profiles f ON f.id=p.profile_id
                WHERE f.public=1 AND r.mode=? AND r.ruleset=? AND r.ended>=?
                GROUP BY f.id ORDER BY wins DESC, rounds DESC, f.name, f.id LIMIT ?
            """, (mode, ruleset, cutoff, limit)).fetchall()
        return [dict(row) for row in rows]


def authorized_room(keys, room, supplied):
    if not isinstance(room, str) or not isinstance(supplied, str) or len(supplied) > 256:
        return False
    expected = keys.get(room)
    return isinstance(expected, str) and bool(expected) and hmac.compare_digest(token_hash(expected), token_hash(supplied))

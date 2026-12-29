import sqlite3
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

from stats_service.store import StatsStore, authorized_room


class StatsStoreTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.path = Path(self.temp.name) / "stats.sqlite"
        self.store = StatsStore(self.path)

    def profile(self, name="Raz", public=True):
        return self.store.create_profile(name, True, public)

    def test_consent_identity_and_privacy(self):
        with self.assertRaises(ValueError):
            self.store.create_profile("Raz", False)
        a, b = self.profile(), self.profile(public=False)
        self.assertNotEqual(a["id"], b["id"])
        self.assertEqual(self.store.authenticate(a["token"]), a["id"])
        self.assertIsNone(self.store.authenticate(a["id"]))
        self.assertTrue(self.store.update_profile(a["id"], "Razputin", False))
        self.assertEqual(self.store.profile(a["id"])["name"], "Razputin")
        self.assertTrue(self.store.delete_profile(a["id"]))
        self.assertIsNone(self.store.authenticate(a["token"]))

    def test_persistence_retries_and_visibility(self):
        a, b = self.profile(), self.profile(public=False)
        entries = [{"id": a["id"], "seconds": 60, "won": True}, {"id": b["id"], "seconds": 30, "won": False}]
        self.assertTrue(self.store.submit_round("official-a", "r1", "race", "course-a", 60, entries))
        self.assertFalse(self.store.submit_round("official-a", "r1", "race", "course-a", 60, entries))
        self.assertTrue(self.store.submit_round("official-b", "r1", "race", "course-b", 60, entries))
        reopened = StatsStore(self.path)
        self.assertEqual(reopened.profile(a["id"])["modes"], [{"mode": "race", "rounds": 2, "wins": 2, "seconds": 120}])
        self.assertEqual(len(reopened.leaderboard("race", "course-a")), 1)
        self.assertEqual(len(reopened.boards()), 2)
        with patch("stats_service.store.time.time", return_value=10**10):
            self.assertEqual(reopened.leaderboard("race", "course-a", 30), [])
        reopened.delete_profile(a["id"])
        self.assertEqual(reopened.leaderboard("race", "course-a"), [])

    def test_invalid_round_is_atomic(self):
        a = self.profile()
        entry = {"id": a["id"], "seconds": 10, "won": True}
        for entries in ([entry, entry], [dict(entry, seconds=11)], [dict(entry, id="unknown")],
                        [dict(entry, won=1)]):
            with self.assertRaises(ValueError):
                self.store.submit_round("room", "r", "mode", "rules", 10, entries)
        self.assertEqual(self.store.boards(), [])
        self.assertTrue(self.store.submit_round("room", "r", "mode", "rules", 10, [entry]))

    def test_room_authorization(self):
        keys = {"official": "x" * 32}
        self.assertTrue(authorized_room(keys, "official", "x" * 32))
        self.assertFalse(authorized_room(keys, "other", "x" * 32))
        self.assertFalse(authorized_room(keys, "official", "wrong"))


if __name__ == "__main__":
    unittest.main()

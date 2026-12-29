from io import BytesIO
import json
import tempfile
import unittest
from pathlib import Path
from unittest.mock import Mock

from stats_service.server import handler_for
from stats_service.store import StatsStore


class StatsHandlerTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.store = StatsStore(Path(temp.name) / "db")
        self.handler = handler_for(self.store, {"official": "a" * 32})

    def request(self, method, path, data=None, token=""):
        request = self.handler.__new__(self.handler)
        request.path = path
        raw = json.dumps(data).encode() if data is not None else b""
        request.headers = {"Content-Length": str(len(raw)), "Authorization": "Bearer " + token}
        request.rfile, request.wfile = BytesIO(raw), BytesIO()
        request.send_response, request.send_header, request.end_headers = Mock(), Mock(), Mock()
        getattr(request, "do_" + method)()
        return request.send_response.call_args.args[0], request.wfile.getvalue()

    def test_consent_and_authorized_rounds(self):
        self.assertEqual(self.request("POST", "/profiles", {"name": "Raz"})[0], 400)
        status, body = self.request("POST", "/profiles", {"name": "<Raz>", "consent": True, "public": True})
        self.assertEqual(status, 201)
        profile = json.loads(body)
        self.assertEqual(self.request("GET", "/profile", token=profile["id"])[0], 401)
        report = {"room": "official", "id": "round1", "mode": "race", "ruleset": "course1",
                  "duration": 60, "completed": True, "ranked": True,
                  "participants": [{"id": profile["id"], "seconds": 50, "won": True}]}
        self.assertEqual(self.request("POST", "/rounds", report, "wrong")[0], 401)
        self.assertEqual(self.request("POST", "/rounds", dict(report, ranked=False), "a" * 32)[0], 400)
        self.assertEqual(self.request("POST", "/rounds", report, "a" * 32)[0], 201)
        self.assertEqual(self.request("POST", "/rounds", report, "a" * 32)[0], 200)
        status, page = self.request("GET", "/leaderboard?mode=race&ruleset=course1")
        self.assertEqual(status, 200)
        self.assertIn(b"&lt;Raz&gt;", page)
        self.assertNotIn(b"<Raz>", page)
        self.assertEqual(self.request("PATCH", "/profile", {"name": "Raz", "public": False}, profile["token"])[0], 200)
        self.assertEqual(self.request("DELETE", "/profile", token=profile["token"])[0], 200)
        self.assertEqual(self.request("GET", "/profile", token=profile["token"])[0], 401)


if __name__ == "__main__":
    unittest.main()

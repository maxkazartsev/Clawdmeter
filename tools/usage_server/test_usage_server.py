"""python3 -m unittest discover -s tools/usage_server   (never runs claude or launchctl)"""

import datetime as dt
import json
import shutil
import socket
import tempfile
import threading
import time
import unittest
import urllib.error
import urllib.request
from pathlib import Path
from unittest import mock

import usage_server as us

FIXTURES = Path(__file__).resolve().parents[2] / "desktop/crates/clawdmeter-core/tests/fixtures"


def at(*args):
    return dt.datetime(*args, tzinfo=dt.timezone.utc).timestamp()


def cli(text):
    return json.dumps({"is_error": False, "result": text})


def reading(now, s=40.0, s_reset=3600, w=10.0, w_reset=86400):
    end = lambda left: None if left is None else now + left
    return {"read_at": now, "session": {"pct": s, "resets_at": end(s_reset)},
            "week": {"pct": w, "resets_at": end(w_reset)}}


class Parse(unittest.TestCase):
    def test_current_format(self):
        r = us.parse_cli(cli(
            "You are currently using your subscription to power your Claude Code usage\n\n"
            "Current session: 31% used · 2h 5m of 5h · resets Oct 13 at 9:20am (Europe/Berlin)\n"
            "Current week (all models): 12% used · day 2 of 7 · resets Jan 3, 2027 at 6pm (Europe/Berlin)\n"
            "Current week (Fable): 77% used · resets Jan 3, 2027 at 6pm (Europe/Berlin)\n\n"
            "  69%  Start fresh when you switch tasks"), at(2026, 10, 13, 4, 25))
        self.assertEqual(r["session"], {"pct": 31.0, "resets_at": at(2026, 10, 13, 7, 20)})
        self.assertEqual(r["week"], {"pct": 12.0, "resets_at": at(2027, 1, 3, 17)})

    def test_desktop_fixtures(self):
        now = at(2026, 10, 13, 5)
        for name in ("pro", "max", "team", "work", "formats-12h", "year-rollover"):
            with self.subTest(name):
                r = us.parse_cli((FIXTURES / (name + ".json")).read_text(), now)
                self.assertIsNotNone(r["week"]["resets_at"])
        for name in ("cli-error", "garbage", "logged-out", "enterprise-spend"):
            with self.subTest(name), self.assertRaises(us.UsageError):
                us.parse_cli((FIXTURES / (name + ".json")).read_text(), now)

    def test_dotted_meridiem_fixture(self):
        # "resets Oct 13, 7 PM (Asia/Tokyo)" and "resets Oct 19, 12:00 a.m. (Asia/Tokyo)"
        r = us.parse_cli((FIXTURES / "formats-12h.json").read_text(), at(2026, 10, 13, 5))
        self.assertEqual(r["session"]["resets_at"], at(2026, 10, 13, 10))
        self.assertEqual(r["week"]["resets_at"], at(2026, 10, 18, 15))

    def test_no_session_line_is_not_started(self):
        r = us.parse_cli((FIXTURES / "not-started.json").read_text(), at(2026, 10, 13, 5))
        self.assertEqual(r["session"], {"pct": 0.0, "resets_at": None})

    def test_missing_week_is_an_error_not_zero(self):
        for text in ("", "Current session: 5% used · resets 7am (UTC)", "Please run /login"):
            with self.assertRaises(us.UsageError):
                us.parse_cli(cli(text), 0)
        for out in ("", "not json", "{}", '{"result":null}', "[]"):
            with self.assertRaises(us.UsageError):
                us.parse_cli(out, 0)

    def test_resets(self):
        now = at(2026, 12, 31, 23, 30)
        for text, want in (
            ("resets Jan 1, 1am (UTC)", at(2027, 1, 1, 1)),
            ("resets Jan 1 at 12am (UTC)", at(2027, 1, 1)),
            ("resets 12:15am (UTC)", at(2027, 1, 1, 0, 15)),
            ("resets Dec 31, 23:00 (UTC)", at(2026, 12, 31, 23)),      # just passed: kept
            ("resets Dec 31, 12pm (UTC)", at(2027, 12, 31, 12)),
            ("resets Feb 29, 2028 at 1pm (UTC)", at(2028, 2, 29, 13)),
            ("resets 12:15 a.m. (UTC)", at(2027, 1, 1, 0, 15)),
            ("resets Jan 1 at 1 P.M. (UTC)", at(2027, 1, 1, 13)),
            ("resets Jan 1 at 1p.m. (UTC)", at(2027, 1, 1, 13)),
            ("resets Jan 1 at 1:05\u202fp. m. (UTC)", at(2027, 1, 1, 13, 5)),
            ("resets Foo 3, 1am (UTC)", None),
            ("resets Jan 1, 1am (Mars/Base)", None),
            ("resets Jan 1, 27:00 (UTC)", None),
            ("", None),
        ):
            with self.subTest(text):
                self.assertEqual(us.parse_reset(text, now), want)


    def test_the_hour_that_repeats(self):
        # Berlin, 25 Oct 2026: 02:30 comes at 00:30 and again at 01:30 UTC.
        text = "resets Oct 25 at 2:30am (Europe/Berlin)"
        first, second = at(2026, 10, 25, 0, 30), at(2026, 10, 25, 1, 30)
        self.assertEqual(us.parse_reset(text, first - 60), first)
        for now in (first, first + 600, second - 60, second + 60):
            self.assertEqual(us.parse_reset(text, now), second)


class Reply(unittest.TestCase):
    def test_counts_down(self):
        now = at(2026, 1, 31, 12)
        r = us.reply(reading(now, s_reset=95 * 60, w_reset=51 * 3600), now + 60)
        self.assertEqual(r, {"session_pct": 40.0, "weekly_pct": 10.0, "session_reset_min": 94,
                             "weekly_reset_hours": 50.98, "updated": "2026-01-31T12:00:00Z"})

    def test_a_passed_reset_is_zero(self):
        r = us.reply(reading(1000), 1000 + 3600)
        self.assertEqual((r["session_pct"], r["session_reset_min"], r["weekly_pct"]), (0.0, None, 10.0))

    def test_an_unknown_reset_keeps_the_number(self):
        r = us.reply(reading(1000, s_reset=None), 5000)
        self.assertEqual((r["session_pct"], r["session_reset_min"]), (40.0, None))


class Schedule(unittest.TestCase):
    def setUp(self):
        self.answers, self.now = [], 1e9
        self.source = us.Source(lambda: self.next_answer(), lambda: True)
        self.source.log = lambda line: None

    def next_answer(self):
        a = self.answers.pop(0)
        if isinstance(a, Exception):
            raise a
        return a

    def wait(self, answer):
        """The pause after a tick that got `answer`."""
        self.answers.append(answer)
        self.source.tick(self.now)
        self.assertEqual(self.answers, [])
        return self.source.next_at - self.now

    def test_cadence(self):
        self.assertEqual(self.wait(reading(self.now)), us.POLL_RUNNING)
        self.source.tick(self.now + us.POLL_RUNNING - 1)   # not due: would pop from an empty list
        for left, want in ((None, us.POLL_IDLE), (200, 260), (5, us.MIN_GAP)):
            self.now = self.source.next_at
            self.assertEqual(self.wait(reading(self.now, s_reset=left)), want)

    def test_misses_back_off_and_recover(self):
        for want in (600, 1200, 1800, 1800):
            self.assertEqual(self.wait(us.UsageError("x")), want)
            self.now = self.source.next_at
        self.assertEqual(self.wait(reading(self.now)), us.POLL_RUNNING)
        self.now = self.source.next_at
        self.assertEqual(self.wait(us.UsageError("x")), 600)

    def test_offline_is_not_a_miss(self):
        self.source.online = lambda: False
        for _ in range(5):
            self.source.tick(self.now)
            self.assertEqual(self.source.next_at, self.now + us.OFFLINE_RETRY)
            self.now = self.source.next_at
        self.source.online = lambda: True
        self.assertEqual(self.wait(us.UsageError("x")), 600)

    def test_clock_set_back(self):
        self.wait(reading(self.now))
        self.now -= 86400
        self.wait(reading(self.now))

    def test_old_reading_is_not_served(self):
        self.assertIsNone(self.source.current(self.now))
        self.wait(reading(self.now))
        self.assertIsNotNone(self.source.current(self.now + us.MAX_AGE - 1))
        self.assertIsNone(self.source.current(self.now + us.MAX_AGE))


class Http(unittest.TestCase):
    def test_statuses(self):
        source = us.Source()
        server = us.make_server(source, 0, "127.0.0.1")
        self.addCleanup(server.server_close)
        self.addCleanup(server.shutdown)
        threading.Thread(target=server.serve_forever, daemon=True).start()

        def get(path):
            try:
                with urllib.request.urlopen("http://127.0.0.1:%d%s" % (server.server_port, path), timeout=5) as r:
                    return r.status, json.load(r)
            except urllib.error.HTTPError as e:
                with e:
                    return e.code, json.load(e)

        self.assertEqual(get("/usage.json")[0], 503)
        source.reading = reading(time.time())
        status, body = get("/usage.json")
        self.assertEqual((status, body["session_pct"]), (200, 40.0))
        self.assertEqual(get("/etc/passwd")[0], 404)
        self.assertTrue(us.answers(server.server_port))

    def test_key(self):
        source = us.Source()
        source.reading = reading(time.time())
        server = us.make_server(source, 0, "127.0.0.1", key="s3cret")
        self.addCleanup(server.server_close)
        self.addCleanup(server.shutdown)
        threading.Thread(target=server.serve_forever, daemon=True).start()
        base = "http://127.0.0.1:%d/usage.json" % server.server_port
        with urllib.request.urlopen(base + "?key=s3cret", timeout=5) as r:
            self.assertEqual(json.load(r)["session_pct"], 40.0)
        for query in ("", "?key=", "?key=s3cre", "?key=S3CRET", "?key=%D1%8F", "?k=s3cret"):
            with self.subTest(query), self.assertRaises(urllib.error.HTTPError) as e:
                urllib.request.urlopen(base + query, timeout=5)
            self.assertEqual(e.exception.code, 404)
            e.exception.close()

    def test_another_program_on_the_port(self):
        class Other(us.BaseHTTPRequestHandler):
            def do_GET(self):
                self.send_response(200)
                self.end_headers()
                self.wfile.write(b"hello")

            def log_message(self, *args):
                pass

        server = us.ThreadingHTTPServer(("127.0.0.1", 0), Other)
        self.addCleanup(server.server_close)
        self.addCleanup(server.shutdown)
        threading.Thread(target=server.serve_forever, daemon=True).start()
        self.assertFalse(us.answers(server.server_port))


class Service(unittest.TestCase):
    def test_install_refuses_a_key(self):
        with mock.patch.dict(us.os.environ, {"USAGE_KEY": "k"}), \
                mock.patch.object(us, "launchctl") as launchctl, mock.patch.object(us.shutil, "copyfile") as copy:
            with self.assertRaises(us.UsageError):
                us.install(1)
        launchctl.assert_not_called()
        copy.assert_not_called()

    def install(self, port, launchctl):
        """install() in a folder of its own, with a stand-in for launchctl."""
        home = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, home)
        plist = home / "agents/x.plist"
        with mock.patch.object(us, "APP_DIR", home / "app"), mock.patch.object(us, "PLIST", plist), \
                mock.patch.object(us, "LOG", home / "logs/x.log"), mock.patch.object(us, "launchctl", launchctl), \
                mock.patch.object(us, "find_claude", return_value="/x/bin/claude"), \
                mock.patch.object(us, "url", return_value="http://mac.local"), mock.patch("builtins.print"), \
                mock.patch.dict(us.os.environ):
            us.os.environ.pop("USAGE_KEY", None)
            try:
                us.install(port)
            finally:
                self.written = plist.exists()

    def test_install_refuses_a_port_someone_answers_on(self):
        server = us.make_server(us.Source(), 0, "127.0.0.1")   # a `serve` left running in a terminal
        self.addCleanup(server.server_close)
        self.addCleanup(server.shutdown)
        threading.Thread(target=server.serve_forever, daemon=True).start()
        calls = []

        def launchctl(*args):
            calls.append(args[0])
            return mock.Mock(returncode=0 if args[0] == "bootstrap" else 1)

        with self.assertRaisesRegex(us.UsageError, "usage server that is still running. Stop it"):
            self.install(server.server_port, launchctl)
        self.assertIn("bootout", calls)          # the old service went first: it isn't what answers
        self.assertNotIn("bootstrap", calls)
        self.assertFalse(self.written)

    def test_install_on_a_free_port(self):
        servers = []

        def launchctl(*args):
            if args[0] == "bootstrap":           # the service comes up
                servers.append(us.make_server(us.Source(), port, "127.0.0.1"))
                threading.Thread(target=servers[0].serve_forever, daemon=True).start()
                return mock.Mock(returncode=0)
            return mock.Mock(returncode=1)

        with socket.socket() as s:
            s.bind(("127.0.0.1", 0))
            port = s.getsockname()[1]
        self.install(port, launchctl)
        self.addCleanup(servers[0].server_close)
        self.addCleanup(servers[0].shutdown)
        self.assertTrue(self.written)

    def test_plist(self):
        with mock.patch.object(us, "find_claude", return_value="/x/bin/claude"):
            p = us.service_plist(Path("/a b/usage_server.py"), 9000)
        self.assertEqual(p["ProgramArguments"][1:], ["/a b/usage_server.py", "serve", "--port", "9000"])
        self.assertTrue(p["EnvironmentVariables"]["PATH"].startswith("/x/bin:"))


if __name__ == "__main__":
    unittest.main()

#!/usr/bin/env python3
"""Serve your Claude Code usage to a Clawdmeter on Wi-Fi.

    /usr/bin/python3 usage_server.py once        print the current usage and exit
    /usr/bin/python3 usage_server.py serve       run in this terminal
    /usr/bin/python3 usage_server.py install     run in the background, from every login
    /usr/bin/python3 usage_server.py uninstall   stop that and remove it

The board polls http://<this Mac>:8787/usage.json (docs/wifi-source.md).
`install` and `uninstall` are for macOS; on a Linux server, docker-compose.yml
next to this file runs `serve`. With USAGE_KEY in the environment, only
/usage.json?key=<USAGE_KEY> is answered; `install` doesn't take a key.

The numbers come from `claude -p /usage`, which Claude Code answers itself: it
sends no message, uses no tokens and never starts a 5-hour window. This
program doesn't read the Claude sign-in. Standard library only, Python 3.9+.

With STT_URL set, it also answers voice questions (voice.py, docs/voice.md);
those are ordinary Claude messages and do count.
"""

import argparse
import datetime as dt
import hmac
import json
import os
import plistlib
import re
import shutil
import socket
import subprocess
import sys
import threading
import time
import urllib.error
import urllib.request
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import parse_qs, urlsplit
from zoneinfo import ZoneInfo

PORT = 8787
LABEL = "com.clawdmeter.usage-server"
HOME = Path.home()
APP_DIR = HOME / ("Library/Application Support/Clawdmeter Usage Server" if sys.platform == "darwin"
                  else ".local/state/clawdmeter-usage-server")
PLIST = HOME / "Library/LaunchAgents" / (LABEL + ".plist")
LOG = HOME / "Library/Logs/clawdmeter-usage-server.log"

# Seconds. Claude Code's usage endpoint is rate-limited, and its own sessions
# use it too: the same budget as the desktop app's (cadence.rs, backoff.rs).
POLL_RUNNING = 300        # a 5-hour window is running
POLL_IDLE = 720           # none is
MIN_GAP = 120
OFFLINE_RETRY = 30        # no network yet, e.g. just after waking up: not a miss
MISS_PAUSES = (600, 1200, 1800)
MAX_AGE = 1800            # an older reading isn't served: the board shows "Stale"
CLI_TIMEOUT = 30

MONTHS = "jan feb mar apr may jun jul aug sep oct nov dec".split()


class UsageError(Exception):
    pass


# ---- Parsing ----

LINE = re.compile(r"^Current (session|week)(?: \(all models\))?: *(\d+(?:\.\d+)?)% used(.*)$", re.M)
RESET = re.compile(
    r"resets (?:(?P<month>[A-Za-z]{3,9}) (?P<day>\d{1,2})(?:, (?P<year>\d{4}))?(?:,| at)? )?"
    r"(?P<hour>\d{1,2})(?::(?P<minute>\d\d))?(?: ?(?P<half>[ap]m))?(?: *\((?P<zone>[^)]+)\))?", re.I)
MERIDIEM = re.compile(r"(?<=\d)\s*([ap])\.?\s?m\b\.?", re.I)   # "12:00 a.m." as RESET's "12:00am"


def parse_reset(text, now):
    """Unix time of "... resets Oct 13 at 7am (Europe/Berlin)", or None.

    The year is only printed when it isn't the current one; without it the
    next occurrence counts, and one less than an hour ago is kept.
    """
    m = RESET.search(MERIDIEM.sub(r"\1m", text))
    if not m:
        return None
    try:
        tz = ZoneInfo(m["zone"]) if m["zone"] else None
        hour = int(m["hour"])
        if m["half"]:
            hour = hour % 12 + (12 if m["half"].lower() == "pm" else 0)
        clock = dt.time(hour, int(m["minute"] or 0))
        oldest = now - 3600
        today = dt.datetime.fromtimestamp(now, tz).date()
        if m["month"]:
            month, day = MONTHS.index(m["month"][:3].lower()) + 1, int(m["day"])
            years = [int(m["year"])] if m["year"] else [today.year - 1, today.year, today.year + 1]
            days = [dt.date(y, month, day) for y in years if (month, day) != (2, 29) or y % 4 == 0]
        else:
            days = [today + dt.timedelta(d) for d in (-1, 0, 1)]
        for d in days:
            at = dt.datetime.combine(d, clock, tz).timestamp()
            if at <= now:   # the hour that repeats when clocks go back: its second pass
                at = dt.datetime.combine(d, clock, tz).replace(fold=1).timestamp()
            if m["year"] or at >= oldest:
                return at
    except (ValueError, KeyError, OSError):   # not a date, or an unknown zone
        pass
    return None


def parse_cli(stdout, now):
    """The reading in the output of `claude --output-format json -p /usage`."""
    try:
        text = json.loads(stdout[stdout.index("{"):])["result"]
        found = {m[1]: m for m in reversed(list(LINE.finditer(text)))}
    except (ValueError, KeyError, TypeError):
        raise UsageError("unexpected output from claude: %.160s" % stdout.strip()) from None
    if "week" not in found:
        # Signed out, not a subscription, or the usage endpoint is resting.
        raise UsageError("no weekly usage in claude's answer: %.160s" % text.strip())
    reading = {"read_at": now}
    for name in ("session", "week"):
        m = found.get(name)   # no session line: no 5-hour window is running
        reading[name] = {"pct": float(m[2]) if m else 0.0, "resets_at": parse_reset(m[3], now) if m else None}
    return reading


def reply(reading, now):
    """What the board gets. A window whose reset has passed is back at 0."""
    def window(w):
        if w["resets_at"] is None:
            return w["pct"], None
        left = w["resets_at"] - now
        return (w["pct"], left) if left > 0 else (0.0, None)

    s_pct, s_left = window(reading["session"])
    w_pct, w_left = window(reading["week"])
    return {
        "session_pct": s_pct,
        "weekly_pct": w_pct,
        "session_reset_min": None if s_left is None else int(s_left // 60),
        "weekly_reset_hours": None if w_left is None else round(w_left / 3600, 2),
        "updated": dt.datetime.fromtimestamp(reading["read_at"], dt.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
    }


# ---- Reading ----

def find_claude():
    extra = [str(HOME / ".local/bin"), str(HOME / ".claude/local"), "/opt/homebrew/bin", "/usr/local/bin"]
    found = shutil.which("claude", path=os.pathsep.join([os.environ.get("PATH", "")] + extra))
    if not found:
        raise UsageError("Claude Code (`claude`) isn't installed")
    return found


def read_usage():
    cwd = APP_DIR / "run"   # one fixed folder: Claude Code keeps state per folder
    cwd.mkdir(parents=True, exist_ok=True)
    cmd = [find_claude(), "--output-format", "json", "--no-session-persistence", "--strict-mcp-config",
           "--settings", '{"disableAllHooks":true}', "-p", "/usage"]
    try:
        p = subprocess.run(cmd, cwd=cwd, stdin=subprocess.DEVNULL, capture_output=True, text=True, timeout=CLI_TIMEOUT)
    except subprocess.TimeoutExpired:
        raise UsageError("claude took longer than %d s" % CLI_TIMEOUT) from None
    except OSError as e:
        raise UsageError("could not run claude: %s" % e) from None
    return parse_cli(p.stdout or p.stderr, time.time())


def online():
    """Whether Claude's API can be reached (a bare connection, no request)."""
    try:
        socket.create_connection(("api.anthropic.com", 443), timeout=5).close()
        return True
    except OSError:
        return False


class Source:
    """Keeps the last reading and decides when to take the next one."""

    def __init__(self, read=read_usage, online=online):
        self.read = read
        self.online = online
        self.reading = None
        self.misses = 0
        self.next_at = 0.0
        self.last_line = None

    def tick(self, now):
        # The second test: the clock was set back.
        if now < self.next_at <= now + max(MISS_PAUSES):
            return
        if not self.online():
            self.next_at = now + OFFLINE_RETRY
            self.log("offline")
            return
        try:
            r = self.read()
        except UsageError as e:
            pause = MISS_PAUSES[min(self.misses, len(MISS_PAUSES) - 1)]
            self.misses += 1
            self.next_at = now + pause
            self.log("no usage, next try in %d min: %s" % (pause // 60, e))
            return
        self.reading, self.misses = r, 0
        reset = r["session"]["resets_at"]
        running = reset is not None and reset > now
        self.next_at = now + (POLL_RUNNING if running else POLL_IDLE)
        if running:   # see the next window soon after this one ends
            self.next_at = min(self.next_at, max(reset + 60, now + MIN_GAP))
        self.log("session %.0f %%, week %.0f %%" % (r["session"]["pct"], r["week"]["pct"]))

    def current(self, now):
        r = self.reading
        return reply(r, now) if r and now - r["read_at"] < MAX_AGE else None

    def log(self, line):
        if line != self.last_line:
            print(time.strftime("%Y-%m-%d %H:%M:%S"), line, flush=True)
        self.last_line = line


# ---- Serving ----

def make_server(source, port, host="", key="", voice=None):
    class Handler(BaseHTTPRequestHandler):
        timeout = 10

        def allowed(self, path):
            url = urlsplit(self.path)
            given = parse_qs(url.query).get("key", [""])[0]
            return url.path == path and (not key or hmac.compare_digest(given.encode(), key.encode()))

        def do_POST(self):
            # Never without a key: every question spends the plan's limits.
            if not voice or not key or not self.allowed("/ask"):
                self.close_connection = True
                return self.answer(404, {"error": "not found"})
            serve_ask(self, voice)

        def do_GET(self):
            # A wrong key looks like any other wrong address.
            if not self.allowed("/usage.json"):
                return self.answer(404, {"error": "not found"})
            body = source.current(time.time())
            if body is None:
                return self.answer(503, {"error": "no recent usage"})
            self.answer(200, body)

        def answer(self, status, body):
            data = json.dumps(body).encode()
            self.send_response(status)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(data)))
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(data)

        def log_message(self, *args):
            pass

    return ThreadingHTTPServer((host, port), Handler)


def url(port):
    # The Bonjour name; the host name can be another one.
    p = subprocess.run(["scutil", "--get", "LocalHostName"], capture_output=True, text=True)
    name = p.stdout.strip() or socket.gethostname().split(".")[0]
    return "http://%s.local:%d/usage.json" % (name, port)


def voice_from_env():
    if not os.environ.get("STT_URL"):
        return None   # `install` copies this file alone, so voice.py is only needed here
    import voice
    return voice.from_env(find_claude, APP_DIR)


def serve_ask(handler, voice):
    import voice as module
    module.serve_ask(handler, voice)


def serve(port):
    source = Source()
    key = os.environ.get("USAGE_KEY", "")
    voice = voice_from_env()
    if voice and not key:
        raise UsageError("voice questions need USAGE_KEY")
    server = make_server(source, port, key=key, voice=voice)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    print("serving /usage.json%s on port %d%s" % (" and /ask" if voice else "", port, ", with a key" if key else ""),
          flush=True)
    while True:
        source.tick(time.time())
        time.sleep(5)   # short, so a Mac that wakes up reads again at once


# ---- Background service (a LaunchAgent) ----

def launchctl(*args):
    return subprocess.run(["launchctl", *args], capture_output=True, text=True)


def service_plist(script, port):
    # An npm-installed claude is a Node script and needs `node` too.
    tools = [str(Path(t).parent) for t in (find_claude(), shutil.which("node")) if t]
    env = {"PATH": os.pathsep.join(tools + ["/usr/bin", "/bin", "/usr/sbin", "/sbin"])}
    if os.environ.get("CLAUDE_CONFIG_DIR"):
        env["CLAUDE_CONFIG_DIR"] = os.environ["CLAUDE_CONFIG_DIR"]
    return {
        "Label": LABEL,
        "ProgramArguments": [sys.executable, str(script), "serve", "--port", str(port)],
        "EnvironmentVariables": env,
        "RunAtLoad": True,
        "KeepAlive": True,
        "ThrottleInterval": 30,
        "StandardOutPath": str(LOG),
        "StandardErrorPath": str(LOG),
    }


def answers(port):
    """Whether this server, not another program, answers on `port`."""
    try:
        with urllib.request.urlopen("http://127.0.0.1:%d/usage.json" % port, timeout=2) as r:
            body = r.read(1000)
    except urllib.error.HTTPError as e:
        with e:
            body = e.read(1000)
    except OSError:
        return False
    return b"session_pct" in body or b"no recent usage" in body


def taken(port):
    """Whether any program listens on `port`."""
    try:
        socket.create_connection(("127.0.0.1", port), timeout=2).close()
        return True
    except OSError:
        return False


def stop_service():
    launchctl("bootout", "gui/%d/%s" % (os.getuid(), LABEL))
    for _ in range(50):   # bootout returns before the service is gone
        if launchctl("print", "gui/%d/%s" % (os.getuid(), LABEL)).returncode:
            return
        time.sleep(0.1)


def install(port):
    if os.environ.get("USAGE_KEY"):
        raise UsageError("install doesn't support USAGE_KEY; unset it, or run `serve` yourself")
    # A copy: macOS keeps background services out of ~/Documents and ~/Desktop.
    script = APP_DIR / "usage_server.py"
    plist = service_plist(script, port)
    stop_service()
    # Checked before the new one starts: a `serve` in a terminal would answer in
    # its place, while the service itself could never bind the port.
    if taken(port):
        raise UsageError("something already answers on port %d%s. Stop it, then run install again (or try --port); "
                         "until then the background service stays off"
                         % (port, ": a usage server that is still running" if answers(port) else ""))
    for d in (APP_DIR, PLIST.parent, LOG.parent):
        d.mkdir(parents=True, exist_ok=True)
    if Path(__file__).resolve() != script.resolve():
        shutil.copyfile(__file__, script)
    PLIST.write_bytes(plistlib.dumps(plist))
    p = launchctl("bootstrap", "gui/%d" % os.getuid(), str(PLIST))
    if p.returncode:
        raise UsageError("launchctl: %s" % (p.stderr or p.stdout).strip())
    for _ in range(20):
        if answers(port):
            break
        time.sleep(0.5)
    else:
        stop_service()
        PLIST.unlink(missing_ok=True)
        raise UsageError("the server didn't start; port %d may be taken (try --port). Log: %s" % (port, LOG))
    print("Running, and at every login. URL for the board:\n  %s\nLog: %s" % (url(port), LOG))


def uninstall():
    stop_service()
    PLIST.unlink(missing_ok=True)
    LOG.unlink(missing_ok=True)
    (APP_DIR / "usage_server.py").unlink(missing_ok=True)
    for d in (APP_DIR / "run", APP_DIR):
        try:
            d.rmdir()   # only when empty
        except OSError:
            pass
    print("Removed.")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("command", choices=["once", "serve", "install", "uninstall"])
    ap.add_argument("--port", type=int, default=PORT)
    args = ap.parse_args()
    if args.command.endswith("install") and sys.platform != "darwin":
        sys.exit("error: %s is for macOS; see docker-compose.yml" % args.command)
    try:
        if args.command == "once":
            print(json.dumps(reply(read_usage(), time.time()), indent=2))
        elif args.command == "serve":
            serve(args.port)
        elif args.command == "install":
            install(args.port)
        else:
            uninstall()
    except (UsageError, OSError) as e:
        sys.exit("error: %s" % e)
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()

"""Voice questions for a Clawdmeter: speech in, Claude's answer out (docs/voice.md).

The board POSTs 16 kHz mono speech to /ask, as IMA ADPCM or raw 16-bit samples,
and reads lines of JSON back on the same connection: {"heard": "..."}, then {"answer": "..."} or
{"error": "..."}; blank lines in between keep the connection alive. The speech
goes to a local recognizer (stt/), the text to `claude -p`, which counts
against your plan like any other message. Claude can search the web and
nothing else: no files, no commands, no MCP servers or claude.ai connectors.
The recording is never stored.
"""

import array
import datetime as dt
import json
import os
import re
import subprocess
import sys
import threading
import time
import unicodedata
import urllib.request
import uuid

RATE = 16000
MAX_SECONDS = 31                       # the board stops at 30
MAX_BYTES = MAX_SECONDS * RATE * 2
MIN_BYTES = RATE * 2 * 3 // 10         # under 0.3 s nobody has said anything
STT_TIMEOUT = 45
CLAUDE_TIMEOUT = 90
KEEP_ALIVE = 4                         # seconds between blank lines
FORGET_AFTER = 15 * 60                 # a question this long after the last starts a new conversation
MAX_ANSWER = 900                       # characters; the board scrolls them

PROMPT = """You answer questions spoken to a small desk display with a 480 pixel screen.
Reply in the language of the question, in plain text: no markdown, lists, links, emoji or source names.
Lead with the answer and keep it under 50 words unless asked for more.
The question comes from speech recognition: read misheard words by their sound, and if it makes no sense, say in a few words what you heard and ask again.
You can search the web, and should when the answer depends on current facts. You can't do anything else, such as setting reminders or changing files; say so when asked."""


ADPCM = "audio/x-ima-adpcm"
STEPS = [7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97,
         107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796,
         876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428,
         4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350,
         22385, 24623, 27086, 29794, 32767]
MOVES = (-1, -1, -1, -1, 2, 4, 6, 8)


class VoiceError(Exception):
    """Its text is shown on the board."""


def adpcm_decode(data):
    """voice_audio.cpp's adpcm_encode() undone, as little-endian 16-bit samples."""
    out = array.array("h", bytes(4 * len(data)))
    guess = index = at = 0
    for byte in data:
        for code in (byte & 15, byte >> 4):
            step = STEPS[index]
            change = (step >> 3) + (step if code & 4 else 0) + (step >> 1 if code & 2 else 0) \
                + (step >> 2 if code & 1 else 0)
            guess = max(-32768, guess - change) if code & 8 else min(32767, guess + change)
            index = min(88, max(0, index + MOVES[code & 7]))
            out[at] = guess
            at += 1
    if sys.byteorder == "big":
        out.byteswap()
    return out.tobytes()


def transcribe(pcm, url):
    req = urllib.request.Request(url, data=pcm, headers={"Content-Type": "application/octet-stream"})
    try:
        with urllib.request.urlopen(req, timeout=STT_TIMEOUT) as r:
            return json.loads(r.read(20000))["text"].strip()
    except (OSError, ValueError, KeyError, AttributeError) as e:
        print("voice: recognizer: %s" % e, flush=True)
        raise VoiceError("Speech recognition isn't working") from None


def for_screen(text, limit=MAX_ANSWER):
    """The text in characters the board's font has, cut at a word."""
    text = re.sub(r"\[([^\]]+)\]\([^)]*\)", r"\1", text)   # a link keeps its words
    text = re.sub(r"\*\*|__|`|^#+ +", "", text, flags=re.M)
    text = re.sub(r"^\s*[-*] +", "\u2022 ", text, flags=re.M)
    out = []
    for ch in unicodedata.normalize("NFC", text):
        if ch == "\n" or " " <= ch <= "~" or "\u00a1" <= ch <= "\u017f" or "\u0400" <= ch <= "\u045f" \
                or ch in "\u0490\u0491\u2013\u2014\u2018\u2019\u201c\u201d\u201e\u2022\u2026\u20ac\u2116\u2212":
            out.append(ch)
        elif ch.isspace():
            out.append(" ")
    text = re.sub(r"[ \t]+", " ", "".join(out))
    text = re.sub(r" *\n *", "\n", text)
    text = re.sub(r"\n{3,}", "\n\n", text).strip()
    if len(text) > limit:
        cut = text[:limit - 1]
        text = (cut.rsplit(None, 1)[0] if " " in cut else cut).rstrip(",;: ") + "\u2026"
    return text


class Voice:
    def __init__(self, find_claude, run_dir, stt_url, model="sonnet", about="",
                 transcribe=transcribe, run=subprocess.run):
        self.find_claude = find_claude
        self.run_dir = run_dir
        self.stt_url = stt_url
        self.model = model
        self.about = about
        self.transcribe = transcribe
        self.run = run
        self.busy = threading.Lock()   # one question at a time: a small server, and one board
        self.session = None
        self.last_at = 0.0

    def claude(self, text, session, resume):
        now = dt.datetime.now().astimezone()
        prompt = "%s\nIt is %s." % (PROMPT, now.strftime("%A, %d %B %Y, %H:%M %Z"))
        if self.about:
            prompt += "\n" + self.about
        self.run_dir.mkdir(parents=True, exist_ok=True)
        cmd = [self.find_claude(), "-p", "--output-format", "json", "--model", self.model,
               "--strict-mcp-config", "--settings", '{"disableAllHooks":true}', "--disable-slash-commands",
               "--tools", "WebSearch", "--allowedTools", "WebSearch", "--system-prompt", prompt,
               "--resume" if resume else "--session-id", session]
        try:
            # The question on stdin: it can't be taken for an option.
            p = self.run(cmd, cwd=self.run_dir, input=text, capture_output=True, text=True, timeout=CLAUDE_TIMEOUT)
        except subprocess.TimeoutExpired:
            raise VoiceError("Claude took too long") from None
        except OSError as e:
            print("voice: claude: %s" % e, flush=True)
            raise VoiceError("Claude Code didn't start") from None
        try:
            d = json.loads(p.stdout[p.stdout.index("{"):])
            answer, failed = d["result"], d.get("is_error")
        except (ValueError, KeyError, TypeError):
            print("voice: claude: %.300s" % (p.stderr or p.stdout).strip(), flush=True)
            return None
        if failed:   # e.g. the plan's limit: Claude Code says so in `result`
            raise VoiceError(for_screen(str(answer), 160) or "Claude couldn't answer")
        return for_screen(str(answer)) or None

    def ask(self, text, now=None):
        now = time.time() if now is None else now
        resume = self.session is not None and 0 <= now - self.last_at < FORGET_AFTER
        session = self.session if resume else str(uuid.uuid4())
        answer = self.claude(text, session, resume)
        if answer is None and resume:   # that conversation is gone: start over
            session = str(uuid.uuid4())
            answer = self.claude(text, session, False)
        if answer is None:
            self.session = None
            raise VoiceError("Claude couldn't answer")
        self.session, self.last_at = session, now
        return answer

    def handle(self, pcm, send):
        """Answer one recording; `send` takes a dict, or None to keep the line alive."""
        if not self.busy.acquire(blocking=False):
            return send({"error": "Still busy with the last question"})
        try:
            started = time.time()
            text = for_screen(self.waiting(lambda: self.transcribe(pcm, self.stt_url), send), 600)
            if not re.search(r"\w", text):
                return send({"error": "I didn't hear anything"})
            heard = time.time()
            send({"heard": text})
            answer = self.waiting(lambda: self.ask(text), send)
            # Never the words themselves: docker keeps this log.
            print("voice: %.1f s of speech, recognized in %.1f s, answered in %.1f s"
                  % (len(pcm) / 2 / RATE, heard - started, time.time() - heard), flush=True)
            send({"answer": answer})
        except VoiceError as e:
            send({"error": str(e)})
        finally:
            self.busy.release()

    @staticmethod
    def waiting(work, send):
        """work() on a thread, with the connection kept alive meanwhile."""
        box = {}

        def target():
            try:
                box["value"] = work()
            except BaseException as e:   # noqa: B902 (raised again below)
                box["error"] = e
        t = threading.Thread(target=target, daemon=True)
        t.start()
        try:
            while True:
                t.join(KEEP_ALIVE)
                if not t.is_alive():
                    break
                send(None)
        finally:
            t.join()   # the board hung up: `busy` still covers what is running
        if "error" in box:
            raise box["error"]
        return box["value"]


def serve_ask(handler, voice):
    """POST /ask on a BaseHTTPRequestHandler; the key is already checked."""
    try:
        size = int(handler.headers.get("Content-Length", ""))
    except ValueError:
        return handler.answer(411, {"error": "length required"})
    packed = handler.headers.get("Content-Type") == ADPCM
    if size > (MAX_BYTES // 4 if packed else MAX_BYTES) or size < 0:
        handler.close_connection = True
        return handler.answer(413, {"error": "too long"})
    pcm = handler.rfile.read(size)
    if len(pcm) != size:
        return
    handler.send_response(200)
    # Not a real event stream, but reverse proxies pass this type on unbuffered.
    handler.send_header("Content-Type", "text/event-stream")
    handler.send_header("Cache-Control", "no-store")
    handler.send_header("Connection", "close")
    handler.end_headers()
    handler.close_connection = True

    def send(obj):
        handler.wfile.write(b"\n" if obj is None else json.dumps(obj, ensure_ascii=False).encode() + b"\n")
        handler.wfile.flush()

    try:
        pcm = adpcm_decode(pcm) if packed else pcm[:size & ~1]
        if len(pcm) < MIN_BYTES:
            return send({"error": "Hold the button while you talk"})
        voice.handle(pcm, send)
    except OSError:
        print("voice: the board hung up", flush=True)


def from_env(find_claude, app_dir):
    """The Voice the environment asks for, or None: STT_URL turns it on."""
    url = os.environ.get("STT_URL", "")
    if not url:
        return None
    return Voice(find_claude, app_dir / "voice", url, os.environ.get("VOICE_MODEL") or "sonnet",
                 os.environ.get("VOICE_ABOUT", ""))

"""Voice questions for a Clawdmeter: speech in, Claude's answer out (docs/voice.md).

The board POSTs 16 kHz mono speech to /ask, as IMA ADPCM or raw 16-bit samples,
and reads lines of JSON back on the same connection: {"heard": "..."}, then {"answer": "..."} or
{"error": "..."}; blank lines in between keep the connection alive. A board
that accepts ADPCM hears the answer too, sentence by sentence: {"speech": n} and
n bytes of it, then {"done": true}. The recording goes to a local recognizer
(stt/), the text to `claude -p`, which counts against your plan like any other
message. Claude can search the web and
nothing else: no files, no commands, no MCP servers or claude.ai connectors.
The recording is never stored.
"""

import array
import contextlib
import datetime as dt
import http.client
import json
import os
import re
import signal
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
REPLACE_TIMEOUT = 20                   # how long a new question waits for the last one to wind up
REPLACED = "Another question came in"
KEEP_ALIVE = 4                         # seconds between blank lines
FORGET_AFTER = 15 * 60                 # a question this long after the last starts a new conversation
MAX_ANSWER = 900                       # characters; the board scrolls them
MAX_SPEECH = 990000                    # ADPCM bytes, 90 s: the board's buffer is 1,000,000
# The voice's languages whose letters the board's font has, or stand-ins for them.
LANGUAGES = set("en bg cs da de es et fi fr hr hu id it lt lv nl pl pt ro ru sk sl sv tr uk".split())

PROMPT = """You answer questions spoken to a small desk display with a 480 pixel screen.
Start with the two-letter code of the language you reply in, in brackets, such as [en]; it isn't shown.
The reply is shown and also read aloud, so write units, ranges and symbols as words.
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


class AdpcmEncoder:
    """voice_audio.cpp's adpcm_encode(), over several pieces."""

    def __init__(self):
        self.guess = self.index = 0

    def encode(self, pcm):
        samples = array.array("h", pcm[:len(pcm) & ~3])
        if sys.byteorder == "big":
            samples.byteswap()
        out = bytearray(len(samples) // 2)
        guess, index = self.guess, self.index
        for i, sample in enumerate(samples):
            step = STEPS[index]
            diff, change, code = sample - guess, step >> 3, 0
            if diff < 0:
                code, diff = 8, -diff
            if diff >= step:
                code, diff, change = code | 4, diff - step, change + step
            if diff >= step >> 1:
                code, diff, change = code | 2, diff - (step >> 1), change + (step >> 1)
            if diff >= step >> 2:
                code, change = code | 1, change + (step >> 2)
            guess = max(-32768, guess - change) if code & 8 else min(32767, guess + change)
            index = min(88, max(0, index + MOVES[code & 7]))
            out[i >> 1] |= code << 4 if i & 1 else code
        self.guess, self.index = guess, index
        return bytes(out)


def synthesize(text, lang, url):
    req = urllib.request.Request(url.rstrip("/") + "/speak", data=json.dumps({"text": text, "lang": lang}).encode())
    with urllib.request.urlopen(req, timeout=STT_TIMEOUT) as r:
        return r.read()


def split_language(answer):
    """("ru", text) of "[ru] text"; without the code, a guess from the letters."""
    m = re.match(r"\s*\[([A-Za-z]{2})(?:-[A-Za-z]+)?\]\s*", answer)
    if m:
        return m[1].lower(), answer[m.end():]
    return "ru" if re.search(r"[\u0400-\u045f]", answer) else "en", answer


def sentences(text, shortest=25):
    """Pieces to speak one after another; short ones join the next, so it flows."""
    out, held = [], ""
    for part in re.split(r"(?<=[.!?\u2026])\s+|\n+", text):
        held = (held + " " + part).strip()
        if len(held) >= shortest:
            out.append(held)
            held = ""
    if held:
        out.append(held)
    return [s for s in out if re.search(r"\w", s)]


def run_claude(cmd, cwd, input, timeout, gone):
    """subprocess.run() that also ends, and never leaves Claude running, once `gone` is set."""
    p = subprocess.Popen(cmd, cwd=cwd, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                         text=True, start_new_session=True)
    end = time.monotonic() + timeout
    try:
        # Not through communicate(), which can lose it at its first timeout. A question fits a pipe.
        with contextlib.suppress(BrokenPipeError), p.stdin:
            p.stdin.write(input)
        p.stdin = None
        while True:
            try:
                out, err = p.communicate(timeout=0.2)
                return subprocess.CompletedProcess(cmd, p.returncode, out, err)
            except subprocess.TimeoutExpired:
                if gone.is_set() or time.monotonic() >= end:
                    raise
    finally:
        if p.poll() is None:
            os.killpg(p.pid, signal.SIGKILL)
            p.communicate()


def transcribe(pcm, url):
    req = urllib.request.Request(url, data=pcm, headers={"Content-Type": "application/octet-stream"})
    try:
        with urllib.request.urlopen(req, timeout=STT_TIMEOUT) as r:
            return json.loads(r.read(20000))["text"].strip()
    except (OSError, http.client.HTTPException, ValueError, KeyError, AttributeError) as e:
        print("voice: recognizer: %s" % type(e).__name__, flush=True)
        raise VoiceError("Speech recognition isn't working") from None


# Letters and signs the font lacks, as the nearest it has.
STAND_INS = str.maketrans("\u0218\u0219\u021a\u021b\u2010\u2011\u2015", "\u015e\u015f\u0162\u0163--\u2014")


def in_font(ch):
    return " " <= ch <= "~" or "\u00a1" <= ch <= "\u017f" or "\u0400" <= ch <= "\u045f" \
        or ch in "\u0490\u0491\u2013\u2014\u2018\u2019\u201c\u201d\u201e\u2022\u2026\u20ac\u2116\u2212"


def for_voice(text, limit=MAX_ANSWER):
    """Plain text in any alphabet, without pictures, cut where for_screen() cuts it."""
    return plain(text, lambda ch: unicodedata.category(ch)[0] in "LMNP" or unicodedata.category(ch) in ("Sm", "Sc")
                 or ch in " \u00b0\u2116", limit)


def for_screen(text, limit=MAX_ANSWER):
    """The text in characters the board's font has, cut at a word."""
    return plain(unicodedata.normalize("NFC", text).translate(STAND_INS), in_font, limit)


def plain(text, keep, limit):
    text = re.sub(r"\[([^\]]+)\]\([^)]*\)", r"\1", text)   # a link keeps its words
    text = re.sub(r"\*\*|__|`|^#+ +", "", text, flags=re.M)
    text = re.sub(r"^\s*[-*] +", "\u2022 ", text, flags=re.M)
    out = []
    for ch in unicodedata.normalize("NFC", text):
        if ch == "\n" or keep(ch):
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
                 transcribe=transcribe, run=run_claude, synthesize=synthesize):
        self.find_claude = find_claude
        self.run_dir = run_dir
        self.stt_url = stt_url
        self.model = model
        self.about = about
        self.transcribe = transcribe
        self.run = run
        self.synthesize = synthesize
        self.busy = threading.Lock()   # one question at a time: a small server, and one board
        self.gone = threading.Event()  # nobody waits for the question that has `busy` any more
        self.lock = threading.Lock()   # for `newest`, and for replacing `gone`
        self.newest = 0                # counts the questions that came in
        self.session = None
        self.last_at = 0.0

    def claude(self, text, session, resume):
        """Claude's answer, as conversation `session`. It carries on `resume`, which stays as it
        was: a question given up on is in nobody's conversation."""
        now = dt.datetime.now().astimezone()
        prompt = "%s\nIt is %s." % (PROMPT, now.strftime("%A, %d %B %Y, %H:%M %Z"))
        if self.about:
            prompt += "\n" + self.about
        self.run_dir.mkdir(parents=True, exist_ok=True)
        try:
            claude = self.find_claude()
        except Exception as e:
            print("voice: %s" % e, flush=True)
            raise VoiceError("Claude Code didn't start") from None
        cmd = [claude, "-p", "--output-format", "json", "--model", self.model,
               "--strict-mcp-config", "--settings", '{"disableAllHooks":true}', "--disable-slash-commands",
               "--tools", "WebSearch", "--allowedTools", "WebSearch", "--system-prompt", prompt,
               "--session-id", session] + (["--resume", resume, "--fork-session"] if resume else [])
        if self.gone.is_set():
            raise VoiceError(REPLACED)
        try:
            # The question on stdin: it can't be taken for an option.
            p = self.run(cmd, cwd=self.run_dir, input=text, timeout=CLAUDE_TIMEOUT, gone=self.gone)
        except subprocess.TimeoutExpired:
            raise VoiceError(REPLACED if self.gone.is_set() else "Claude took too long") from None
        except OSError as e:
            print("voice: claude: %s" % e, flush=True)
            raise VoiceError("Claude Code didn't start") from None
        try:
            d = json.loads(p.stdout[p.stdout.index("{"):])
            answer, failed = d["result"], d.get("is_error")
        except (ValueError, KeyError, TypeError):
            print("voice: claude: no answer, exit status %s" % p.returncode, flush=True)   # its output may quote
            return None
        if failed:   # e.g. the plan's limit: Claude Code says so in `result`
            raise VoiceError(for_screen(str(answer), 160) or "Claude couldn't answer")
        return str(answer) if split_language(str(answer))[1].strip() else None

    def ask(self, text, now=None):
        now = time.time() if now is None else now
        resume = self.session if 0 <= now - self.last_at < FORGET_AFTER else None
        session = str(uuid.uuid4())
        answer = self.claude(text, session, resume)
        if answer is None and resume:   # that conversation is gone: start over
            session = str(uuid.uuid4())
            answer = self.claude(text, session, None)
        if answer is None:
            self.session = None
            raise VoiceError("Claude couldn't answer")
        self.session, self.last_at = session, now
        return answer

    def speak(self, text, lang, send, send_bytes):
        if lang not in LANGUAGES:
            return
        encoder, total = AdpcmEncoder(), 0
        for sentence in sentences(text):
            if self.gone.is_set():
                return
            try:
                pcm = self.waiting(lambda s=sentence: self.synthesize(s, lang, self.stt_url), send)
            except (OSError, http.client.HTTPException, ValueError) as e:   # the text is on the screen already
                print("voice: speaker: %s" % type(e).__name__, flush=True)
                return
            data = encoder.encode(pcm)
            total += len(data)
            if total > MAX_SPEECH:
                return
            send({"speech": len(data)})
            send_bytes(data)

    def handle(self, pcm, send, send_bytes=None):
        """Answer one recording; `send` takes a dict, or None to keep the line alive.
        `send_bytes`, for a board that speaks, takes the ADPCM a {"speech": n} announced."""
        refused = self.take_over(send)
        if refused:
            return send({"error": refused})
        try:
            started = time.time()
            text = self.waiting(lambda: self.transcribe(pcm, self.stt_url), send)[:2000]
            if not re.search(r"\w", text):
                return send({"error": "I didn't hear anything"})
            shown = for_screen(text, 600)
            if not re.search(r"\w", shown):   # not worth a question: the answer couldn't be read
                raise VoiceError("This screen can't show that language")
            heard = time.time()
            send({"heard": shown})
            lang, answer = split_language(self.waiting(lambda: self.ask(text), send))
            shown = for_screen(answer)
            if not shown:
                raise VoiceError("This screen can't show that language")
            # Never the words themselves: docker keeps this log.
            print("voice: %.1f s of speech, recognized in %.1f s, answered in %.1f s"
                  % (len(pcm) / 2 / RATE, heard - started, time.time() - heard), flush=True)
            send({"answer": shown})
            if send_bytes:
                self.speak(for_voice(answer), lang, send, send_bytes)
                send({"done": True})
        except VoiceError as e:
            send({"error": str(e)})
        finally:
            self.busy.release()

    def take_over(self, send):
        """Take `busy`, ending the question that has it: whoever asks again has given up on that
        one. Only the newest question gets it. None, or why not."""
        with self.lock:
            self.newest += 1
            mine = self.newest
            self.gone.set()
        end = time.monotonic() + REPLACE_TIMEOUT
        while not self.busy.acquire(timeout=min(KEEP_ALIVE, max(end - time.monotonic(), 0))):
            if self.newest != mine:
                return REPLACED
            if time.monotonic() >= end:
                return "Still busy with the last question"
            send(None)
        with self.lock:
            if self.newest == mine:
                self.gone = threading.Event()
                return None
        self.busy.release()
        return REPLACED

    def waiting(self, work, send):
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
        except BaseException:
            self.gone.set()   # the board hung up: Claude stops
            raise
        finally:
            t.join()   # `busy` covers what still runs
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

    def send_bytes(data):
        handler.wfile.write(data)
        handler.wfile.flush()

    try:
        pcm = adpcm_decode(pcm) if packed else pcm[:size & ~1]
        if len(pcm) < MIN_BYTES:
            return send({"error": "Hold the button while you talk"})
        voice.handle(pcm, send, send_bytes if ADPCM in handler.headers.get("Accept", "") else None)
    except OSError:
        print("voice: the board hung up", flush=True)


def from_env(find_claude, app_dir):
    """The Voice the environment asks for, or None: STT_URL turns it on."""
    url = os.environ.get("STT_URL", "")
    if not url:
        return None
    return Voice(find_claude, app_dir / "voice", url, os.environ.get("VOICE_MODEL") or "sonnet",
                 os.environ.get("VOICE_ABOUT", ""))

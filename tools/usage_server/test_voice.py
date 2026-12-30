"""python3 -m unittest discover -s tools/usage_server   (never runs claude or the recognizer)"""

import array
import http.client
import json
import subprocess
import sys
import tempfile
import threading
import time
import unittest
import urllib.error
import urllib.request
from pathlib import Path
from unittest import mock

import usage_server as us
import voice

SPEECH = b"\1\0" * voice.RATE


class FakeClaude:
    def __init__(self, *results):
        self.results = list(results)
        self.calls = []

    def __call__(self, cmd, **kw):
        self.calls.append((cmd, kw))
        r = self.results.pop(0) if self.results else "An answer."
        if isinstance(r, Exception):
            raise r
        out = r if isinstance(r, dict) else {"result": r, "is_error": False}
        return subprocess.CompletedProcess(cmd, 0, stdout=json.dumps(out) if out else "", stderr="")


def option(cmd, name):
    return cmd[cmd.index(name) + 1]


class Case(unittest.TestCase):
    def make(self, *results, heard="How are you?"):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.claude = FakeClaude(*results)
        return voice.Voice(lambda: "claude", Path(tmp.name) / "voice", "http://stt", run=self.claude,
                           transcribe=lambda pcm, url: heard, synthesize=self.synthesize)

    def synthesize(self, text, lang, url):
        self.spoken.append((lang, text))
        return b"\0\0" * 800

    def setUp(self):
        p = mock.patch("builtins.print")
        self.printed = p.start()
        self.spoken = []
        self.addCleanup(p.stop)

    def sent(self, v, pcm=SPEECH):
        out = []
        v.handle(pcm, out.append)
        return out


class Ask(Case):
    def test_heard_then_answer(self):
        self.assertEqual(self.sent(self.make("Fine.")), [{"heard": "How are you?"}, {"answer": "Fine."}])

    def test_claude_can_only_search(self):
        self.sent(self.make())
        cmd, kw = self.claude.calls[0]
        self.assertEqual(option(cmd, "--tools"), "WebSearch")
        self.assertIn("--strict-mcp-config", cmd)
        self.assertEqual(kw["input"], "How are you?")
        self.assertNotIn("How are you?", cmd)

    def test_the_log_never_has_the_words(self):
        self.sent(self.make("Secret answer", heard="Secret question"))
        self.assertNotIn("Secret", str(self.printed.call_args_list))

    def test_conversation_goes_on_then_ends(self):
        v = self.make()
        v.ask("one", now=1000)
        v.ask("two", now=1000 + voice.FORGET_AFTER - 1)
        v.ask("three", now=1000 + 3 * voice.FORGET_AFTER)
        one, two, three = (c[0] for c in self.claude.calls)
        self.assertEqual(option(two, "--resume"), option(one, "--session-id"))
        self.assertIn("--fork-session", two)   # one given up on stays out of the conversation
        self.assertNotIn("--resume", three)
        self.assertEqual(len({option(c, "--session-id") for c in (one, two, three)}), 3)

    def test_lost_conversation_starts_over(self):
        v = self.make("one", {}, "two")
        v.ask("a", now=1)
        self.assertEqual(v.ask("b", now=2), "two")
        self.assertNotIn("--resume", self.claude.calls[2][0])

    def test_errors_reach_the_board(self):
        limit = {"is_error": True, "result": "You've hit your limit · resets 3pm"}
        self.assertEqual(self.sent(self.make(limit))[-1], {"error": "You've hit your limit · resets 3pm"})
        self.assertEqual(self.sent(self.make(subprocess.TimeoutExpired("claude", 1)))[-1],
                         {"error": "Claude took too long"})
        self.assertEqual(self.sent(self.make({}))[-1], {"error": "Claude couldn't answer"})

    def test_silence_asks_nobody(self):
        for heard in ("", " . "):
            self.assertEqual(self.sent(self.make(heard=heard)), [{"error": "I didn't hear anything"}])
            self.assertEqual(self.claude.calls, [])

    def test_one_at_a_time_and_free_again_after_an_error(self):
        v = self.make({})
        with v.busy, mock.patch.object(voice, "REPLACE_TIMEOUT", 0.05), mock.patch.object(voice, "KEEP_ALIVE", 0.02):
            out = self.sent(v)
        self.assertEqual((out[0], out[-1]), (None, {"error": "Still busy with the last question"}))
        self.assertEqual(self.claude.calls, [])
        self.sent(v)
        self.assertFalse(v.busy.locked())

    def slow(self, v):
        """A real process in Claude's place, which would take 30 s."""
        def run(cmd, **kw):
            return voice.run_claude([sys.executable, "-c", "import time; time.sleep(30)"], **kw)
        v.run = run
        return v

    def test_claude_stops_when_the_board_hangs_up(self):
        v = self.slow(self.make())

        def hung_up(obj):
            if obj is None:
                raise BrokenPipeError
        t = time.time()
        with mock.patch.object(voice, "KEEP_ALIVE", 0.02), self.assertRaises(BrokenPipeError):
            v.handle(SPEECH, hung_up)
        self.assertLess(time.time() - t, 5)
        self.assertFalse(v.busy.locked())
        v.run = self.claude                      # and the next one is answered
        self.assertEqual(self.sent(v)[-1], {"answer": "An answer."})

    def test_a_new_question_replaces_the_last(self):
        v, first = self.slow(self.make()), []
        with mock.patch.object(voice, "KEEP_ALIVE", 0.05):
            t = threading.Thread(target=v.handle, args=(SPEECH, first.append))
            t.start()
            while None not in first:
                time.sleep(0.01)
            v.run = self.claude
            self.assertEqual([x for x in self.sent(v) if x], [{"heard": "How are you?"}, {"answer": "An answer."}])
            t.join(5)
        self.assertEqual(first[-1], {"error": "Another question came in"})

    def test_the_newest_of_two_waiting_questions_wins(self):
        v, older, newest = self.make(), [], []
        with mock.patch.object(voice, "KEEP_ALIVE", 0.02):
            v.busy.acquire()
            threads = []
            for out in (older, newest):
                threads.append(threading.Thread(target=v.handle, args=(SPEECH, out.append)))
                threads[-1].start()
                while None not in out:
                    time.sleep(0.005)
            threads[0].join(5)
            v.busy.release()
            threads[1].join(5)
        self.assertEqual([x for x in older if x], [{"error": "Another question came in"}])
        self.assertEqual(newest[-1], {"answer": "An answer."})
        self.assertFalse(v.busy.locked())

    def test_a_question_replaced_while_recognized_never_reaches_claude(self):
        v = self.make()
        v.transcribe = lambda pcm, url: v.gone.set() or "How are you?"
        self.assertEqual(self.sent(v)[-1], {"error": "Another question came in"})
        self.assertEqual(self.claude.calls, [])

    def test_run_claude(self):
        code = "import sys; print(sys.stdin.read()[::-1]); sys.exit(3)"
        p = voice.run_claude([sys.executable, "-c", code], cwd=".", input="abc", timeout=20, gone=threading.Event())
        self.assertEqual((p.stdout.strip(), p.returncode), ("cba", 3))
        voice.run_claude([sys.executable, "-c", "pass"], cwd=".", input="x" * 2000, timeout=20, gone=threading.Event())
        with self.assertRaises(subprocess.TimeoutExpired):
            voice.run_claude([sys.executable, "-c", "import time; time.sleep(30)"], cwd=".", input="",
                             timeout=0.3, gone=threading.Event())

    def test_every_alphabet_reaches_claude(self):
        heard = "\u0218i \u021bara aceasta? 10\u201112"
        out = self.sent(self.make("[ro] Bucure\u0219ti.", heard=heard))
        self.assertEqual(self.claude.calls[0][1]["input"], heard)
        self.assertEqual(out, [{"heard": "\u015ei \u0163ara aceasta? 10-12"}, {"answer": "Bucure\u015fti."}])

    def test_a_language_the_screen_cannot_show(self):
        no = {"error": "This screen can't show that language"}
        self.assertEqual(self.sent(self.make(heard="\u03a0\u03bf\u03b9\u03b1;")), [no])
        self.assertEqual(self.claude.calls, [])          # not spent on an answer nobody can read
        self.assertEqual(self.sent(self.make("[el] \u0391\u03b8\u03ae\u03bd\u03b1"))[-1], no)
        self.assertEqual(len(self.claude.calls), 1)

    def test_claude_code_missing(self):
        v = self.make()
        v.find_claude = mock.Mock(side_effect=us.UsageError("not installed"))
        self.assertEqual(self.sent(v)[-1], {"error": "Claude Code didn't start"})

    def test_no_answer_logs_no_words(self):
        v = self.make()
        v.run = lambda cmd, **kw: subprocess.CompletedProcess(cmd, 1, stdout="Secret", stderr="Secret")
        self.assertEqual(self.sent(v)[-1], {"error": "Claude couldn't answer"})
        self.assertNotIn("Secret", str(self.printed.call_args_list))


class Speak(Case):
    def test_sentence_by_sentence(self):
        out = []
        v = self.make("[ru] Да. Сегодня вечером прохладно и облачно. Возьмите с собой тёплую куртку!")
        v.handle(SPEECH, out.append, out.append)
        self.assertEqual(self.spoken, [("ru", "Да. Сегодня вечером прохладно и облачно."),
                                       ("ru", "Возьмите с собой тёплую куртку!")])
        self.assertEqual(out[1], {"answer": "Да. Сегодня вечером прохладно и облачно. Возьмите с собой тёплую куртку!"})
        self.assertEqual(out[2:], [{"speech": 400}, b"\0" * 400] * 2 + [{"done": True}])

    def test_a_language_it_cannot_speak_is_only_shown(self):
        out = []
        self.make("[ja] Hai.").handle(SPEECH, out.append, out.append)
        self.assertEqual(out[1:], [{"answer": "Hai."}, {"done": True}])

    def test_a_broken_speaker_leaves_the_text(self):
        for error in (OSError, http.client.IncompleteRead(b"")):
            v, out = self.make("[en] Fine."), []
            v.synthesize = mock.Mock(side_effect=error)
            v.handle(SPEECH, out.append, out.append)
            self.assertEqual(out[1:], [{"answer": "Fine."}, {"done": True}])

    def test_the_voice_gets_the_letters_the_font_lacks(self):
        self.make("[ro] **Bucure\u0219ti**, 5 \u20ac \U0001f324").handle(SPEECH, [].append, [].append)
        self.assertEqual(self.spoken, [("ro", "Bucure\u0219ti, 5 \u20ac")])

    def test_language_code(self):
        self.assertEqual(voice.split_language("[pt-BR] Oi"), ("pt", "Oi"))
        self.assertEqual(voice.split_language("Привет"), ("ru", "Привет"))
        self.assertEqual(voice.split_language("Hi [en] there"), ("en", "Hi [en] there"))

    def test_encoder_is_the_boards(self):
        pcm = array.array("h", [0, 40, 120, 300, 700, 1500, 3000, 2000, -500, -4000, -12000, -32768, 32767, 20000,
                                5000, 5]).tobytes()
        e = voice.AdpcmEncoder()
        self.assertEqual(e.encode(pcm[:12]) + e.encode(pcm[12:]),
                         bytes([0x70, 0x77, 0x77, 0x47, 0xFF, 0xFF, 0x17, 0x8A]))


class Screen(unittest.TestCase):
    def test_plain_text(self):
        self.assertEqual(voice.for_screen("## Погода\n**+18 °C**, `ясно` 🌤️\n- [NWS](https://x.y/z)\n\n\n\nВсё"),
                         "Погода\n+18 °C, ясно\n\u2022 NWS\n\nВсё")

    def test_cut_at_a_word(self):
        s = voice.for_screen("слово " * 400)
        self.assertLessEqual(len(s), voice.MAX_ANSWER)
        self.assertTrue(s.endswith("слово\u2026"))


class Adpcm(unittest.TestCase):
    def test_the_boards_bytes(self):   # the same as test_voice/test_main.cpp's
        got = array.array("h", voice.adpcm_decode(bytes([0x70, 0x77, 0x77, 0x47, 0xFF, 0xFF, 0x17, 0x8A])))
        self.assertEqual(list(got), [0, 11, 41, 104, 240, 533, 1164, 1978, 336, -3184, -10732, -26912, 7775, 20061, 1440, -1945])


class Http(Case):
    def start(self, v, key="secret"):
        server = us.make_server(us.Source(), 0, "127.0.0.1", key=key, voice=v)
        threading.Thread(target=server.serve_forever, daemon=True).start()
        self.addCleanup(server.server_close)
        self.addCleanup(server.shutdown)
        return "http://127.0.0.1:%d" % server.server_port

    def post(self, url, data=SPEECH):
        with urllib.request.urlopen(urllib.request.Request(url, data=data), timeout=5) as r:
            return [json.loads(x) for x in r.read().splitlines() if x]

    def test_answers_line_by_line(self):
        base = self.start(self.make("Хорошо."))
        self.assertEqual(self.post(base + "/ask?key=secret"), [{"heard": "How are you?"}, {"answer": "Хорошо."}])
        self.assertIn("error", self.post(base + "/ask?key=secret", b"\0" * 100)[0])

    def test_adpcm_is_unpacked(self):
        v = self.make()
        v.transcribe = lambda pcm, url: "%d bytes" % len(pcm)
        req = urllib.request.Request(self.start(v) + "/ask?key=secret", data=b"\0" * 8000,
                                     headers={"Content-Type": voice.ADPCM})
        with urllib.request.urlopen(req, timeout=5) as r:
            self.assertEqual(json.loads(r.readline()), {"heard": "32000 bytes"})

    def test_refused(self):
        base = self.start(self.make())
        asked = self.claude
        cases = ((base + "/ask", SPEECH, 404), (base + "/ask?key=wrong", SPEECH, 404),
                 (base + "/usage.json?key=secret", SPEECH, 404),
                 (base + "/ask?key=secret", b"\0" * (voice.MAX_BYTES + 2), 413),
                 (self.start(None) + "/ask?key=secret", SPEECH, 404),
                 (self.start(self.make(), key="") + "/ask", SPEECH, 404))
        for url, data, status in cases:
            with self.subTest(url=url, size=len(data)):
                try:
                    self.post(url, data)
                    self.fail("answered")
                except urllib.error.HTTPError as e:
                    self.assertEqual(e.code, status)
                    e.close()
                except (urllib.error.URLError, ConnectionError):
                    self.assertEqual(status, 413)   # closed before the whole recording was sent
        self.assertEqual(asked.calls + self.claude.calls, [])
        self.assertEqual(self.post(base + "/ask?key=secret")[-1], {"answer": "An answer."})


if __name__ == "__main__":
    unittest.main()

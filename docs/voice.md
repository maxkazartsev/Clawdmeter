# Ask Claude out loud

Hold the left button (BOOT), talk, let go. The question goes to your usage
server, which turns it into text and asks Claude Code there; the answer comes
up on the screen and is read aloud. Only the Waveshare ESP32-S3-Touch-AMOLED-2.16 has this so
far, and only with [Bluetooth off](wifi-source.md#without-bluetooth), when
that button has no keyboard to press.

![The voice screen in the simulator: listening, then the answer](images/voice-sim.png)

- Up to 30 seconds a question, in the 25 European languages the recognizer
  knows except Greek, which the screen's font lacks; it detects which. The
  press also wakes a sleeping board.
- The voice starts 2 to 3 seconds after the text, at the chime's volume. It
  isn't the Claude app's voice, which Anthropic doesn't offer for use
  elsewhere. Maltese answers are only shown.
- An answer stays up while it is read, then 20 seconds plus reading time. Drag
  to scroll, tap to close and silence it; a tap also gives up on a question
  still being answered, and holding the button asks the next one.
- A question within 15 minutes of the last continues that conversation.
- Claude can search the web and nothing else: no files, commands, MCP servers
  or connectors, so a misheard question can't change anything.
- Each question is an ordinary Claude message: it counts against your plan and
  can start a 5-hour window. Reading the usage still never does.

## Set up the server

The [server on the internet](wifi-source.md#a-server-on-the-internet) also
runs the recognizer and the voice, in a container of its own. It takes about
1.2 GB of memory and 1.9 GB of disk; on two cloud vCPUs, 9 seconds of speech
take 1.5 to 2 seconds to recognize and about 3.5 to say. Copy all of `tools/usage_server`, then:

```bash
printf 'COMPOSE_PROFILES=voice\nSTT_URL=http://clawdmeter-stt:8790/\n' >> .env
docker compose up -d --build
```

Optional in `.env`: `TZ` (the time Claude is told, such as `Europe/Berlin`),
`VOICE_ABOUT` (a sentence told to Claude with every question, such as where
you are), `VOICE_MODEL` (`sonnet` by default; any `claude --model` name),
`VOICE_SPEAKER` (which of the ten voices, 0 to 9) and `VOICE_SPEED` (1.1 by
default). `docker compose up -d` applies a change.

The board needs nothing new: it posts to `/ask` next to its `usage.json`, with
the same key.

## Privacy

The recording goes to your server over the usage URL's connection, is
recognized there and is never written to disk. The text goes to Claude as in
any Claude Code session, and the conversation is kept in the container's
volume the way Claude Code keeps its sessions. The log has only durations. The
answer is turned into speech on the server too, and that container has no
way out to the internet.

## The request

`POST /ask?key=<USAGE_KEY>`: 16 kHz mono speech, `Content-Type:
audio/x-ima-adpcm` (4 bits a sample, low half first, starting from predictor 0
and step 0, no header) or anything else for raw 16-bit little-endian samples.
The reply is lines of JSON on the same connection, with blank lines every 4
seconds to keep it alive:

```
{"heard": "What's the capital of Peru?"}
{"answer": "Lima."}
```

With `Accept: audio/x-ima-adpcm` the answer is also spoken, a sentence or so
at a time, and the reply goes on: `{"speech": 20480}`, then that many bytes of
22.05 kHz mono ADPCM (one stream across all the pieces, coded as above), and
at the end `{"done": true}`. A voice that fails only leaves the pieces out.

`{"error": "..."}` ends it instead; the board shows its text. Without a
`USAGE_KEY`, or with a wrong one, `/ask` answers 404. One question is
answered at a time: a new one ends the last, and Claude stops when the board
hangs up.

## In the firmware

| File | Role |
| --- | --- |
| `voice.cpp` | The phases (listening, sending, thinking, answer, problem) and their screen, on `lv_layer_top` in front of everything but a firmware update |
| `voice_model.cpp`, `voice_audio.cpp` | Pure: the reply's lines, times, the `/ask` URL; resampling, ADPCM, loudness (`test_voice`) |
| `hal/mic_hal.h`, `boards/…/mic.cpp` | The ES7210 microphone converter, on the I2S clocks the chime keeps running at 44.1 kHz; powered only while recording |
| `voice_net.h`, `boards/…/voice_net.cpp` | The request, on a task of its own; it connects while the button is still held |
| `hal/speech_hal.h`, `boards/…/speech.cpp` | Plays the speech while it arrives, through `chime.cpp`'s codec and amp; a ding due meanwhile is dropped |

`-DBOARD_HAS_VOICE=1` in `platformio.ini` turns it on for a board that has the
last three. Serial: `voice [start|stop|close]` works the button and prints the
state; `mic [seconds]` records and dumps raw samples. In the simulator,
`SIM_WIFI_ONLY=1` gives the button a pretend server (`SIM_VOICE_ANSWER`,
`SIM_VOICE_ERROR`).

Speech recognition: [Parakeet TDT 0.6B v3](https://huggingface.co/nvidia/parakeet-tdt-0.6b-v3)
by NVIDIA (CC-BY-4.0). Voice: [Supertonic 3](https://github.com/supertone-inc/supertonic)
by Supertone (its files carry the MIT License). Both run on
[sherpa-onnx](https://github.com/k2-fsa/sherpa-onnx) (Apache-2.0). The screen's font is [Inter](https://github.com/rsms/inter) (SIL
OFL 1.1, `assets/Inter-OFL.txt`).

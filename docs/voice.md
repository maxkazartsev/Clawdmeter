# Ask Claude out loud

Hold the left button (BOOT), talk, let go. The question goes to your usage
server, which turns it into text and asks Claude Code there; the answer comes
up on the screen. Only the Waveshare ESP32-S3-Touch-AMOLED-2.16 has this so
far, and only with [Bluetooth off](wifi-source.md#without-bluetooth), when
that button has no keyboard to press.

- Up to 30 seconds a question, in any of the 25 languages the recognizer
  knows; it detects which. The press also wakes a sleeping board.
- An answer stays up 20 seconds plus reading time. Drag to scroll, tap to
  close; a tap also gives up on a question still being answered.
- A question within 15 minutes of the last continues that conversation.
- Claude can search the web and nothing else: no files, commands, MCP servers
  or connectors, so a misheard question can't change anything.
- Each question is an ordinary Claude message: it counts against your plan and
  can start a 5-hour window. Reading the usage still never does.

## Set up the server

The [server on the internet](wifi-source.md#a-server-on-the-internet) also
runs the recognizer, in a container of its own. It takes about 1 GB of memory
and 700 MB of disk; on two cloud vCPUs, 9 seconds of speech take 1.5
to 2 seconds. Copy all of `tools/usage_server`, then:

```bash
printf 'COMPOSE_PROFILES=voice\nSTT_URL=http://clawdmeter-stt:8790/\n' >> .env
docker compose up -d --build
```

Optional in `.env`: `TZ` (the time Claude is told, such as `Europe/Berlin`),
`VOICE_ABOUT` (a sentence told to Claude with every question, such as where
you are) and `VOICE_MODEL` (`sonnet` by default; any `claude --model` name).

The board needs nothing new: it posts to `/ask` next to its `usage.json`, with
the same key.

## Privacy

The recording goes to your server over the usage URL's connection, is
recognized there and is never written to disk. The text goes to Claude as in
any Claude Code session, and the conversation is kept in the container's
volume the way Claude Code keeps its sessions. The log has only durations. The
recognizer's container has no network access.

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

`{"error": "..."}` ends it instead; the board shows its text. Without a
`USAGE_KEY`, or with a wrong one, `/ask` answers 404. One question is
answered at a time.

## In the firmware

| File | Role |
| --- | --- |
| `voice.cpp` | The phases (listening, sending, thinking, answer, problem) and their screen, on `lv_layer_top` in front of everything but a firmware update |
| `voice_model.cpp`, `voice_audio.cpp` | Pure: the reply's lines, times, the `/ask` URL; resampling, ADPCM, loudness (`test_voice`) |
| `hal/mic_hal.h`, `boards/…/mic.cpp` | The ES7210 microphone converter, on the I2S clocks the chime keeps running at 44.1 kHz; powered only while recording |
| `voice_net.h`, `boards/…/voice_net.cpp` | The request, on a task of its own |

`-DBOARD_HAS_VOICE=1` in `platformio.ini` turns it on for a board that has the
last two. Serial: `voice [start|stop|close]` works the button and prints the
state; `mic [seconds]` records and dumps raw samples. In the simulator,
`SIM_WIFI_ONLY=1` gives the button a pretend server (`SIM_VOICE_ANSWER`,
`SIM_VOICE_ERROR`).

Speech recognition: [Parakeet TDT 0.6B v3](https://huggingface.co/nvidia/parakeet-tdt-0.6b-v3)
by NVIDIA (CC-BY-4.0), run by [sherpa-onnx](https://github.com/k2-fsa/sherpa-onnx)
(Apache-2.0). The screen's font is [Inter](https://github.com/rsms/inter) (SIL
OFL 1.1, `assets/Inter-OFL.txt`).

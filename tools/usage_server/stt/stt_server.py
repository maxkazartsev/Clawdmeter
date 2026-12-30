#!/usr/bin/env python3
"""Speech to text and back for voice.py.

POST /          raw 16 kHz mono 16-bit samples -> {"text": ...}
POST /speak     {"text": ..., "lang": "ru"} -> raw 22.05 kHz mono 16-bit samples

NVIDIA's Parakeet TDT 0.6B v3 (25 European languages, English and Russian
among them, detected by itself) hears, Supertone's Supertonic 3 speaks, both
through sherpa-onnx on the CPU. Only usage_server.py's container can reach it;
nothing is stored or logged.
"""

import json
import os
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

import numpy as np
import sherpa_onnx

RATE = 16000
MAX_BYTES = 31 * RATE * 2
MODEL = os.environ.get("MODEL_DIR", "/model")

recognizer = sherpa_onnx.OfflineRecognizer.from_transducer(
    encoder=MODEL + "/encoder.int8.onnx", decoder=MODEL + "/decoder.int8.onnx",
    joiner=MODEL + "/joiner.int8.onnx", tokens=MODEL + "/tokens.txt",
    num_threads=2, model_type="nemo_transducer")
one_at_a_time = threading.Lock()

VOICE = os.environ.get("TTS_DIR", "/voice")
speaker = sherpa_onnx.OfflineTts(sherpa_onnx.OfflineTtsConfig(model=sherpa_onnx.OfflineTtsModelConfig(
    supertonic=sherpa_onnx.OfflineTtsSupertonicModelConfig(
        duration_predictor=VOICE + "/duration_predictor.int8.onnx", text_encoder=VOICE + "/text_encoder.int8.onnx",
        vector_estimator=VOICE + "/vector_estimator.int8.onnx", vocoder=VOICE + "/vocoder.int8.onnx",
        tts_json=VOICE + "/tts.json", unicode_indexer=VOICE + "/unicode_indexer.bin",
        voice_style=VOICE + "/voice.bin"),
    num_threads=2)))
SPEAKER = int(os.environ.get("VOICE_SPEAKER") or 0) % speaker.num_speakers
SPEED = float(os.environ.get("VOICE_SPEED") or 1.1)
STEPS = 5          # more sound a little better and take longer
MAX_TEXT = 1000

# Half-band low-pass for 44.1 -> 22.05 kHz.
_n = np.arange(-31, 32)
HALF = np.sinc(_n * 0.46) * np.hamming(63)
HALF /= HALF.sum()


def speak(text, lang):
    config = sherpa_onnx.GenerationConfig()
    config.sid, config.num_steps, config.speed = SPEAKER, STEPS, SPEED
    config.extra["lang"] = lang
    with one_at_a_time:
        audio = speaker.generate(text, config)
    samples = np.asarray(audio.samples, dtype=np.float32)
    if not len(samples) or audio.sample_rate != 44100:
        raise ValueError("no speech")
    samples = np.convolve(samples, HALF, mode="same")[::2]
    peak = float(np.abs(samples).max())
    return (samples * (0.8 / peak if peak > 0.05 else 1.0) * 32767).astype("<i2").tobytes()


def recognize(pcm):
    samples = np.frombuffer(pcm, dtype="<i2").astype(np.float32) / 32768
    peak = float(np.abs(samples).max()) if len(samples) else 0.0
    if peak > 0:
        samples = samples * min(0.7 / peak, 30.0)   # someone across the room
    with one_at_a_time:
        stream = recognizer.create_stream()
        stream.accept_waveform(RATE, samples)
        recognizer.decode_stream(stream)
        return stream.result.text.strip()


class Handler(BaseHTTPRequestHandler):
    timeout = 15

    def do_POST(self):
        size = int(self.headers.get("Content-Length") or 0)
        if self.path == "/speak":
            if not 0 < size <= 4 * MAX_TEXT:
                return self.answer(400, {"error": "bad length"})
            try:
                asked = json.loads(self.rfile.read(size))
                return self.answer(200, speak(asked["text"][:MAX_TEXT], asked["lang"]))
            except (ValueError, KeyError, TypeError):
                return self.answer(400, {"error": "can't say that"})
        if not 0 < size <= MAX_BYTES or size % 2:
            return self.answer(400, {"error": "bad length"})
        self.answer(200, {"text": recognize(self.rfile.read(size))})

    def do_GET(self):   # the container's health check
        self.answer(200, {"ok": True})

    def answer(self, status, body):
        raw = isinstance(body, bytes)
        data = body if raw else json.dumps(body).encode()
        self.send_response(status)
        self.send_header("Content-Type", "application/octet-stream" if raw else "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def log_message(self, *args):
        pass


if __name__ == "__main__":
    print("ready", flush=True)
    ThreadingHTTPServer(("", 8790), Handler).serve_forever()

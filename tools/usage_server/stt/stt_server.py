#!/usr/bin/env python3
"""Speech to text for voice.py: POST raw 16 kHz mono 16-bit samples, get {"text": ...}.

NVIDIA's Parakeet TDT 0.6B v3 (25 European languages, English and Russian
among them, detected by itself) through sherpa-onnx, on the CPU. Only
usage_server.py's container can reach it; nothing is stored or logged.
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
        if not 0 < size <= MAX_BYTES or size % 2:
            return self.answer(400, {"error": "bad length"})
        self.answer(200, {"text": recognize(self.rfile.read(size))})

    def do_GET(self):   # the container's health check
        self.answer(200, {"ok": True})

    def answer(self, status, body):
        data = json.dumps(body).encode()
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def log_message(self, *args):
        pass


if __name__ == "__main__":
    print("ready", flush=True)
    ThreadingHTTPServer(("", 8790), Handler).serve_forever()

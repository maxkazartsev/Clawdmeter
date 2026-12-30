# The speech recognizer behind voice.py (docs/voice.md): sherpa-onnx (Apache-2.0)
# with Parakeet TDT 0.6B v3 (NVIDIA, CC-BY-4.0) to hear and Supertonic 3
# (Supertone) to speak, about 1.2 GB of memory.
FROM python:3.12-slim
RUN pip install --no-cache-dir --root-user-action=ignore sherpa-onnx==2.0.4 numpy
ADD --checksum=sha256:75746d7d8c3c386eb12e4a853f97bc821c577f2635aba078777ed3466c5dfd2f --chmod=644 \
  https://huggingface.co/csukuangfj/sherpa-onnx-nemo-parakeet-tdt-0.6b-v3-int8/resolve/1b9656b62082e659d631466eedad15e7fa75b2e0/encoder.int8.onnx /model/
ADD --checksum=sha256:0222a86147299d4dee90edf95b6d13827edb42ad8b7c9cf0b2582f030937c0b5 --chmod=644 \
  https://huggingface.co/csukuangfj/sherpa-onnx-nemo-parakeet-tdt-0.6b-v3-int8/resolve/1b9656b62082e659d631466eedad15e7fa75b2e0/decoder.int8.onnx /model/
ADD --checksum=sha256:cbd02f3696e9944970111fb439d9c3fd365a80374565f13f2b9c7007d253fc98 --chmod=644 \
  https://huggingface.co/csukuangfj/sherpa-onnx-nemo-parakeet-tdt-0.6b-v3-int8/resolve/1b9656b62082e659d631466eedad15e7fa75b2e0/joiner.int8.onnx /model/
ADD --checksum=sha256:d58544679ea4bc6ac563d1f545eb7d474bd6cfa467f0a6e2c1dc1c7d37e3c35d --chmod=644 \
  https://huggingface.co/csukuangfj/sherpa-onnx-nemo-parakeet-tdt-0.6b-v3-int8/resolve/1b9656b62082e659d631466eedad15e7fa75b2e0/tokens.txt /model/
ADD --checksum=sha256:82fa96f91c4ef8abaae3a14a3f4153facf88bed821d1f7331cec2700f432c427 \
  https://github.com/k2-fsa/sherpa-onnx/releases/download/tts-models/sherpa-onnx-supertonic-3-tts-int8-2026-05-11.tar.bz2 /tmp/voice.tar.bz2
RUN python3 -c "import tarfile; tarfile.open('/tmp/voice.tar.bz2').extractall('/tmp', filter='data')" \
 && mv /tmp/sherpa-onnx-supertonic-3-tts-int8-2026-05-11 /voice && rm /tmp/voice.tar.bz2 \
 && chmod -R a+rX /model /voice
COPY --chmod=644 stt_server.py /stt_server.py
USER nobody
CMD ["python3", "/stt_server.py"]

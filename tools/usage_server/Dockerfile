# Claude Code plus usage_server.py, for a Linux server (docs/wifi-source.md).
FROM debian:12-slim
RUN apt-get update \
 && apt-get install -y --no-install-recommends ca-certificates curl python3 tzdata \
 && rm -rf /var/lib/apt/lists/* \
 && useradd --create-home app \
 && install -d -o app -g app -m 700 /data
USER app
RUN curl -fsSL https://claude.ai/install.sh | bash
# The sign-in lives in the volume. Rebuild the image to update Claude Code.
ENV PATH=/home/app/.local/bin:/usr/bin:/bin CLAUDE_CONFIG_DIR=/data DISABLE_AUTOUPDATER=1
COPY usage_server.py /usage_server.py
VOLUME /data
CMD ["python3", "/usage_server.py", "serve"]

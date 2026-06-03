#!/bin/bash
set -e
HOST="${1:-127.0.0.1}"
PORT="${2:-8765}"

echo "== health =="
curl -s "http://${HOST}:${PORT}/health"
echo
echo

echo "== text chat =="
curl -s -X POST "http://${HOST}:${PORT}/chat" \
  -H "Content-Type: application/json" \
  -d '{"message":"你好，一句话介绍你自己"}'
echo
echo

echo "== voice (proxy must run with ASR_MOCK=1) =="
python3 - "$HOST" "$PORT" <<'PY'
import base64, json, math, struct, sys, urllib.request
host, port = sys.argv[1], sys.argv[2]
rate = 16000
pcm = b"".join(
    struct.pack("<h", int(8000 * math.sin(2 * math.pi * 440 * i / rate)))
    for i in range(rate // 2)
)
body = json.dumps({
    "sample_rate": rate,
    "sample_count": len(pcm) // 2,
    "audio_b64": base64.b64encode(pcm).decode("ascii"),
}).encode()
req = urllib.request.Request(
    f"http://{host}:{port}/voice",
    data=body,
    headers={"Content-Type": "application/json"},
)
with urllib.request.urlopen(req, timeout=120) as resp:
    print(resp.read().decode())
PY

echo
echo "OK"

#!/usr/bin/env python3
"""Local proxy: ESP32 -> Mac -> ASR(FunASR) + Zhipu LLM (+ optional image)."""

from __future__ import annotations

import base64
import io
import json
import os
import re
import struct
import sys
import urllib.error
import urllib.request
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

from asr_engine import asr_status, transcribe_pcm
from tts_engine import synthesize_tts_pcm, tts_status

INFO_FILE = Path(__file__).resolve().parent.parent / "info.txt"
DEFAULT_PORT = 8765

IMAGE_KEYWORDS = (
    "画", "图片", "图像", "生成图", "生成图片", "生成一张", "画一", "画个",
    "帮我画", "作图", "配图", "draw", "image", "picture",
)
IMAGE_PROMPT_RE = re.compile(
    r"^(请|帮我|给我|麻烦)?(生成|画|作|制作|绘制|创作)(一张|一幅|一个|个)?(图片|图像|图)?[：:，,\s]*"
)


def extract_image_prompt(message: str) -> str:
    text = IMAGE_PROMPT_RE.sub("", message.strip()).strip()
    text = re.sub(r"^[的了啦吧啊呢\s]+", "", text)
    return text if len(text) >= 2 else message.strip()


def parse_info_txt(path: Path) -> dict[str, str]:
    cfg: dict[str, str] = {}
    if not path.exists():
        return cfg
    for raw in path.read_text(encoding="utf-8").splitlines():
        line = raw.strip()
        if not line or line.startswith("#") or line.startswith("="):
            continue
        if line.startswith("【"):
            continue
        parts = re.split(r"\s{2,}", line, maxsplit=1)
        if len(parts) == 2:
            key = parts[0].strip()
            if key not in cfg:
                cfg[key] = parts[1].strip()
    return cfg


def rgb565_pack(pil_img) -> bytes:
    img = pil_img.convert("RGB")
    out = bytearray()
    for r, g, b in img.getdata():
        v = ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3)
        out.append((v >> 8) & 0xFF)
        out.append(v & 0xFF)
    return bytes(out)


def encode_rgb565_b64(pil_img, max_size: int = 120) -> str:
    img = pil_img.copy()
    img.thumbnail((max_size, max_size))
    w, h = img.size
    payload = struct.pack(">HH", w, h) + rgb565_pack(img)
    return base64.b64encode(payload).decode("ascii")


class ZhipuClient:
    def __init__(self, cfg: dict[str, str]):
        self.api_key = cfg.get("ZAI_API_KEY", os.getenv("ZAI_API_KEY", ""))
        self.base = cfg.get("API 基址", "https://open.bigmodel.cn/api/paas/v4/").rstrip("/")
        self.chat_model = cfg.get("ZAI_CHAT_MODEL", "glm-4-flash")
        self.image_model = cfg.get("ZAI_IMAGE_MODEL", "cogview-3-flash")
        self.system_prompt = cfg.get(
            "CHAT_SYSTEM_PROMPT",
            "口语简短回答，最多2句、不超过30字",
        )
        self.max_tokens = int(cfg.get("CHAT_MAX_TOKENS", "256"))
        self.enable_image = cfg.get("ENABLE_IMAGE_GEN", cfg.get("ENABLE_IMAGE", "0")) == "1"
        self.image_max_size = int(cfg.get("IMAGE_MAX_SIZE", "160"))

    def _post_json(self, path: str, payload: dict) -> dict:
        if not self.api_key:
            raise RuntimeError("Missing ZAI_API_KEY in info.txt")
        url = f"{self.base}/{path.lstrip('/')}"
        data = json.dumps(payload).encode("utf-8")
        req = urllib.request.Request(
            url,
            data=data,
            headers={
                "Authorization": f"Bearer {self.api_key}",
                "Content-Type": "application/json",
            },
            method="POST",
        )
        with urllib.request.urlopen(req, timeout=90) as resp:
            return json.loads(resp.read().decode("utf-8"))

    def chat(self, message: str) -> str:
        payload = {
            "model": self.chat_model,
            "messages": [
                {"role": "system", "content": self.system_prompt},
                {"role": "user", "content": message},
            ],
            "max_tokens": self.max_tokens,
        }
        data = self._post_json("chat/completions", payload)
        choices = data.get("choices") or []
        if not choices:
            raise RuntimeError("Empty LLM response")
        return choices[0]["message"]["content"].strip()

    def generate_image_b64(self, prompt: str) -> str:
        from PIL import Image

        clean_prompt = extract_image_prompt(prompt)
        payload = {"model": self.image_model, "prompt": clean_prompt}
        print(f"[proxy] image gen prompt={clean_prompt!r}", flush=True)
        data = self._post_json("images/generations", payload)
        items = data.get("data") or []
        if not items:
            raise RuntimeError("Empty image response")
        url = items[0].get("url", "")
        if not url:
            raise RuntimeError("No image URL")
        with urllib.request.urlopen(url, timeout=90) as resp:
            raw = resp.read()
        img = Image.open(io.BytesIO(raw))
        return encode_rgb565_b64(img, self.image_max_size)


def should_generate_image(message: str, enable_image: bool) -> bool:
    if not enable_image:
        return False
    lower = message.lower()
    return any(k in message or k in lower for k in IMAGE_KEYWORDS)


class ChatHandler(BaseHTTPRequestHandler):
    cfg: dict[str, str]
    client: ZhipuClient

    def log_message(self, fmt: str, *args) -> None:
        print(f"[proxy] {self.address_string()} {fmt % args}")

    def _send_json(self, code: int, payload: dict) -> None:
        body = json.dumps(payload, ensure_ascii=False).encode("utf-8")
        self.send_response(code)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def _send_bytes(self, code: int, body: bytes, content_type: str, extra_headers: dict | None = None) -> None:
        self.send_response(code)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(body)))
        if extra_headers:
            for key, value in extra_headers.items():
                self.send_header(key, value)
        self.end_headers()
        self.wfile.write(body)

    def _read_json(self) -> dict:
        length = int(self.headers.get("Content-Length", "0"))
        raw = self.rfile.read(length) if length else b"{}"
        return json.loads(raw.decode("utf-8"))

    def do_GET(self) -> None:
        if self.path == "/health":
            st = asr_status(self.cfg)
            self._send_json(
                200,
                {
                    "ok": True,
                    "llm": bool(self.client.api_key),
                    "asr": st,
                    "image_gen": self.client.enable_image,
                    "tts": tts_status(self.cfg),
                },
            )
            return
        self._send_json(404, {"ok": False, "error": "not found"})

    def _read_voice_pcm(self) -> tuple[int, int, bytes]:
        sample_rate = int(self.headers.get("X-Sample-Rate", "16000"))
        sample_count = int(self.headers.get("X-Sample-Count", "0"))
        length = int(self.headers.get("Content-Length", "0"))
        if sample_count <= 0 or length <= 0:
            raise ValueError("missing audio")

        pcm = self.rfile.read(length)
        expected = sample_count * 2
        if len(pcm) < expected:
            raise ValueError(f"audio too short: {len(pcm)} < {expected}")
        return sample_rate, sample_count, pcm[:expected]

    def _transcribe_request_pcm(self) -> tuple[int, int, str]:
        sample_rate, sample_count, pcm = self._read_voice_pcm()
        print(
            f"[proxy] voice pcm from {self.client_address[0]}: "
            f"rate={sample_rate} samples={sample_count} bytes={len(pcm)}",
            flush=True,
        )
        asr_text = transcribe_pcm(pcm, sample_rate, self.cfg)
        if not asr_text:
            raise ValueError("ASR empty result")
        return sample_rate, sample_count, asr_text

    def do_POST(self) -> None:
        try:
            if self.path in ("/chat", "/chat/"):
                self._handle_chat()
            elif self.path in ("/tts", "/tts/"):
                self._handle_tts()
            elif self.path in ("/voice/asr", "/voice/asr/"):
                self._handle_voice_asr_pcm()
            elif self.path in ("/voice/pcm", "/voice/pcm/"):
                self._handle_voice_pcm()
            elif self.path in ("/voice", "/voice/"):
                self._handle_voice()
            else:
                self._send_json(404, {"ok": False, "error": "not found"})
        except json.JSONDecodeError:
            self._send_json(400, {"ok": False, "error": "invalid json"})
        except (urllib.error.HTTPError, urllib.error.URLError, RuntimeError, ValueError) as exc:
            self._send_json(500, {"ok": False, "error": str(exc), "reply": ""})

    def _handle_voice_asr_pcm(self) -> None:
        _, _, asr_text = self._transcribe_request_pcm()
        print(f"[proxy] voice/asr ok: {asr_text!r}", flush=True)
        self._send_json(200, {"ok": True, "asr_text": asr_text})

    def _handle_chat(self) -> None:
        req = self._read_json()
        message = (req.get("message") or "").strip()
        if not message:
            self._send_json(400, {"ok": False, "error": "empty message"})
            return

        reply = self.client.chat(message)
        payload = {"ok": True, "reply": reply}
        if should_generate_image(message, self.client.enable_image):
            try:
                payload["image_rgb565_b64"] = self.client.generate_image_b64(message)
                print("[proxy] chat image ok", flush=True)
            except Exception as exc:  # noqa: BLE001
                print(f"[proxy] chat image failed: {exc}", flush=True)
                payload["reply"] = f"{reply}\n(图片生成失败)"
        self._send_json(200, payload)

    def _handle_tts(self) -> None:
        req = self._read_json()
        text = (req.get("text") or "").strip()
        if not text:
            self._send_json(400, {"ok": False, "error": "empty text"})
            return

        st = tts_status(self.cfg)
        if not st.get("ready"):
            self._send_json(503, {"ok": False, "error": "tts not ready"})
            return

        sample_rate, pcm = synthesize_tts_pcm(text, self.cfg)
        sample_count = len(pcm) // 2
        print(
            f"[proxy] tts ok text={text[:24]!r} samples={sample_count} rate={sample_rate}",
            flush=True,
        )
        self._send_bytes(
            200,
            pcm,
            "application/octet-stream",
            {
                "X-Sample-Rate": str(sample_rate),
                "X-Sample-Count": str(sample_count),
            },
        )

    def _handle_voice_pcm(self) -> None:
        _, _, asr_text = self._transcribe_request_pcm()
        reply = self.client.chat(asr_text)
        print(f"[proxy] voice/pcm ok: asr={asr_text!r} reply={reply!r}", flush=True)
        payload = {"ok": True, "asr_text": asr_text, "reply": reply}
        if should_generate_image(asr_text, self.client.enable_image):
            payload["image_rgb565_b64"] = self.client.generate_image_b64(asr_text)
        self._send_json(200, payload)

    def _handle_voice(self) -> None:
        req = self._read_json()
        sample_rate = int(req.get("sample_rate") or 16000)
        sample_count = int(req.get("sample_count") or 0)
        audio_b64 = req.get("audio_b64") or ""
        print(f"[proxy] voice: rate={sample_rate} samples={sample_count} b64_len={len(audio_b64)}")
        if sample_count <= 0 or not audio_b64:
            self._send_json(400, {"ok": False, "error": "missing audio"})
            return

        pcm = base64.b64decode(audio_b64)
        expected = sample_count * 2
        if len(pcm) < expected:
            raise ValueError(f"audio too short: {len(pcm)} < {expected}")
        pcm = pcm[:expected]

        asr_text = transcribe_pcm(pcm, sample_rate, self.cfg)
        if not asr_text:
            self._send_json(400, {"ok": False, "error": "ASR empty result"})
            return

        reply = self.client.chat(asr_text)
        print(f"[proxy] voice ok: asr={asr_text!r} reply={reply!r}")
        payload = {"ok": True, "asr_text": asr_text, "reply": reply}
        if should_generate_image(asr_text, self.client.enable_image):
            payload["image_rgb565_b64"] = self.client.generate_image_b64(asr_text)
        self._send_json(200, payload)


def main() -> None:
    cfg = parse_info_txt(INFO_FILE)
    port = int(cfg.get("CHAT_PROXY_PORT", DEFAULT_PORT))
    client = ZhipuClient(cfg)
    ChatHandler.cfg = cfg
    ChatHandler.client = client

    host = "0.0.0.0"
    print(f"Proxy listening on http://{host}:{port}")
    print(f"  GET  /health")
    print(f"  POST /chat   {{message}}")
    print(f"  POST /tts    {{text}} -> PCM")
    print(f"  POST /voice/asr raw PCM -> {{asr_text}}")
    print(f"  POST /voice/pcm  raw PCM + X-Sample-Rate / X-Sample-Count")
    print(f"  POST /voice      {{sample_rate, sample_count, audio_b64}}")
    print(f"Config: {INFO_FILE}")
    print(f"LLM: {client.chat_model} | image={'on' if client.enable_image else 'off'} | tts={tts_status(cfg).get('ready')}")
    if not client.api_key:
        print("WARNING: ZAI_API_KEY missing", file=sys.stderr)

    server = ThreadingHTTPServer((host, port), ChatHandler)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        print("\nStopped.")


if __name__ == "__main__":
    main()

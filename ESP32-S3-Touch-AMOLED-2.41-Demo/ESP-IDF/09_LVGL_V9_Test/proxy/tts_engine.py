"""Edge TTS -> 16-bit mono PCM for ESP32 speaker."""

from __future__ import annotations

import asyncio
import shutil
import subprocess
from typing import Optional


def tts_status(cfg: dict[str, str]) -> dict:
    enabled = cfg.get("ENABLE_PIPELINE_TTS", cfg.get("ENABLE_TTS", "0")) == "1"
    provider = cfg.get("TTS_PROVIDER", "edge")
    if enabled and provider != "edge":
        provider = "edge"
    ready = enabled and provider == "edge"
    if ready:
        try:
            import edge_tts  # noqa: F401
        except ImportError:
            ready = False
    if ready and not shutil.which("ffmpeg"):
        ready = False
    return {
        "enabled": enabled,
        "provider": provider,
        "ready": ready,
        "voice": cfg.get("TTS_EDGE_VOICE", "zh-CN-XiaoxiaoNeural"),
    }


def synthesize_tts_pcm(text: str, cfg: dict[str, str]) -> tuple[int, bytes]:
    import edge_tts

    clean = (text or "").strip()
    max_chars = int(cfg.get("CHAT_TTS_MAX_CHARS", "32"))
    if max_chars > 0:
        clean = clean[:max_chars]
    if not clean:
        raise ValueError("empty tts text")

    voice = cfg.get("TTS_EDGE_VOICE", "zh-CN-XiaoxiaoNeural")
    sample_rate = int(cfg.get("TTS_SAMPLE_RATE", "24000"))

    async def _collect_mp3() -> bytes:
        communicate = edge_tts.Communicate(clean, voice)
        chunks = bytearray()
        async for chunk in communicate.stream():
            if chunk["type"] == "audio":
                chunks.extend(chunk["data"])
        return bytes(chunks)

    mp3 = asyncio.run(_collect_mp3())
    if not mp3:
        raise RuntimeError("edge-tts returned empty audio")

    ffmpeg = shutil.which("ffmpeg")
    if not ffmpeg:
        raise RuntimeError("ffmpeg not found (brew install ffmpeg)")

    proc = subprocess.run(
        [
            ffmpeg,
            "-hide_banner",
            "-loglevel",
            "error",
            "-i",
            "pipe:0",
            "-f",
            "s16le",
            "-acodec",
            "pcm_s16le",
            "-ac",
            "1",
            "-ar",
            str(sample_rate),
            "pipe:1",
        ],
        input=mp3,
        capture_output=True,
        timeout=60,
        check=False,
    )
    if proc.returncode != 0:
        err = proc.stderr.decode("utf-8", errors="replace").strip()
        raise RuntimeError(err or "ffmpeg decode failed")

    if len(proc.stdout) < 2:
        raise RuntimeError("tts pcm too short")

    return sample_rate, proc.stdout

"""Local ASR for ESP32 voice upload. Primary backend: FunASR (see info.txt)."""

from __future__ import annotations

import io
import os
import wave
from typing import Optional

_model = None
_model_error: Optional[str] = None


def _pcm16_to_wav(pcm_bytes: bytes, sample_rate: int) -> bytes:
    buf = io.BytesIO()
    with wave.open(buf, "wb") as wf:
        wf.setnchannels(1)
        wf.setsampwidth(2)
        wf.setframerate(sample_rate)
        wf.writeframes(pcm_bytes)
    return buf.getvalue()


def _load_model(cfg: dict[str, str]):
    global _model, _model_error
    if _model is not None or _model_error is not None:
        return

    if os.getenv("ASR_MOCK", "0") == "1":
        _model = "mock"
        return

    provider = cfg.get("ASR_PROVIDER", "funasr")
    if provider != "funasr":
        _model_error = f"Unsupported ASR_PROVIDER={provider}"
        return

    model_name = cfg.get("ASR_FUNASR_MODEL", "paraformer-zh")
    punc_model = cfg.get("ASR_FUNASR_PUNC", "ct-punc-c")
    device = cfg.get("ASR_DEVICE", "cpu")
    hf_endpoint = cfg.get("HF_ENDPOINT")
    if hf_endpoint:
        os.environ.setdefault("HF_ENDPOINT", hf_endpoint)

    try:
        from funasr import AutoModel

        _model = AutoModel(
            model=model_name,
            punc_model=punc_model,
            device=device,
        )
        print(f"[asr] FunASR ready: {model_name} + {punc_model}")
    except Exception as exc:  # noqa: BLE001
        _model_error = (
            f"FunASR not ready: {exc}. "
            "Run: pip install funasr modelscope torch torchaudio"
        )
        print(f"[asr] {_model_error}")


def asr_status(cfg: dict[str, str]) -> dict:
    _load_model(cfg)
    if _model == "mock":
        return {"ready": True, "backend": "mock"}
    if _model is not None:
        return {"ready": True, "backend": "funasr"}
    return {"ready": False, "backend": "funasr", "error": _model_error or "unknown"}


def transcribe_pcm(pcm_bytes: bytes, sample_rate: int, cfg: dict[str, str]) -> str:
    if os.getenv("ASR_MOCK", "0") == "1":
        return "你好，这是语音测试"

    _load_model(cfg)
    if _model is None:
        raise RuntimeError(_model_error or "ASR model not loaded")

    wav_bytes = _pcm16_to_wav(pcm_bytes, sample_rate)
    wav_path = "/tmp/esp32_voice.wav"
    with open(wav_path, "wb") as f:
        f.write(wav_bytes)

    result = _model.generate(input=wav_path)
    if not result:
        return ""

    item = result[0]
    if isinstance(item, dict):
        text = item.get("text") or item.get("sentence") or ""
    else:
        text = str(item)
    return text.strip()

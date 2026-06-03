# Chat Proxy (Mac)

**Mac 必须开启本服务**，ESP32 才能聊天/语音识别。

## 1. 安装

```bash
cd proxy
python3 -m venv .venv
source .venv/bin/activate
pip install -r requirements.txt
```

## 2. 启动（每次使用前）

```bash
python3 chat_proxy.py
```

服务监听 `0.0.0.0:8765`，提供：

| 接口 | 用途 |
|------|------|
| `GET /health` | 健康检查 |
| `POST /chat` | 文字 → 智谱 LLM |
| `POST /voice` | PCM 音频 → FunASR → 智谱 LLM |

## 3. 配置

- `../info.txt`：WiFi、智谱 API Key、ASR/LLM 模型
- `../main/wifi_config.h`：`CHAT_PROXY_HOST` = 本机局域网 IP

查 Mac IP：

```bash
ipconfig getifaddr en0
```

## 4. 连通性测试（Mac 上）

```bash
curl http://127.0.0.1:8765/health
curl -X POST http://127.0.0.1:8765/chat -H 'Content-Type: application/json' -d '{"message":"你好"}'
```

临时 mock ASR（未装 FunASR 时）：

```bash
ASR_MOCK=1 python3 chat_proxy.py
```

## 5. 真实 FunASR

```bash
pip install funasr modelscope torch torchaudio
python3 chat_proxy.py
```

首次运行会下载 ModelScope 模型，较慢。

## 6. 开发板用法

- **按住 BOOT**：说话（最多 4 秒）→ 松手自动上传
- **文字输入 + Send**：文字聊天

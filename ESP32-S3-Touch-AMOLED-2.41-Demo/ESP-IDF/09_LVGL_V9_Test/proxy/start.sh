#!/bin/bash
set -euo pipefail
DIR="$(cd "$(dirname "$0")" && pwd)"
PY="${IDF_PYTHON:-/Users/mac/.espressif/python_env/idf5.5_py3.13_env/bin/python3}"
exec "$PY" "$DIR/chat_proxy.py"

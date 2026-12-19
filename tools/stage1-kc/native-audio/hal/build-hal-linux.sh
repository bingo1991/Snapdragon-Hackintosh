#!/usr/bin/env bash
# Cross-build a universal arm64 + arm64e CoreAudio HAL on the ASUS Ubuntu host.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../../../.." && pwd)"
exec python3 "$ROOT/tools/stage1-kc/native-audio/hal/build-hal-linux.py" "$@"

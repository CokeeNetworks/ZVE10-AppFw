#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
cd "${REPO_ROOT}"

for arg in "$@"; do
  if [[ "$arg" == --hardware ]]; then
    exec uv run --no-project --isolated --python '>=3.10' \
      --with pyusb --with libusb-package --with pyserial \
      --with pycryptodome --with pyelftools python tools/flasher/app.py "$@"
  fi
done

exec python3 -IB tools/flasher/app.py "$@"

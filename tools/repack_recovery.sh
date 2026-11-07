#!/usr/bin/env bash
set -euo pipefail

ROOT=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
python3 "$ROOT/repack_recovery.py" \
    --base "$ROOT/vendor_boot.img" \
    --recovery "$ROOT/recovery.cpio.lz4" \
    --output "$ROOT/vendor_boot-repacked.img"

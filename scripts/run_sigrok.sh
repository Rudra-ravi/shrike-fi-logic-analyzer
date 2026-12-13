#!/usr/bin/env bash
# Permanent wrapper for sigrok-cli (uses local tools/sysroot bundle if system sigrok-cli is absent)
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
SYSROOT="$ROOT/tools/sysroot"

if [[ -x "$SYSROOT/usr/bin/sigrok-cli" ]]; then
    export LD_LIBRARY_PATH="$SYSROOT/usr/lib/x86_64-linux-gnu${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
    export SIGROKDECODE_DIR="$SYSROOT/usr/share/libsigrokdecode/decoders"
    exec "$SYSROOT/usr/bin/sigrok-cli" "$@"
elif command -v sigrok-cli >/dev/null 2>&1; then
    exec sigrok-cli "$@"
else
    echo "ERROR: sigrok-cli not found. Install sigrok-cli or run scripts/setup_toolchain.sh" >&2
    exit 1
fi

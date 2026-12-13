#!/usr/bin/env bash
# Reproducible CLI toolchain installer for Shrike-Fi Logic Analyzer
# Installs:
#   - Project-Inkwell/forgefpga-flow (nextpnr-himbaechel + SLG47910 device DB)
#   - yowasp-yosys 0.71 in a local Python virtualenv
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
TOOLS="$ROOT/tools"
mkdir -p "$TOOLS"

echo "==> [1/3] Cloning Project-Inkwell/forgefpga-flow..."
if [[ ! -d "$TOOLS/forgefpga-flow" ]]; then
    git clone --depth 1 --recurse-submodules --shallow-submodules \
        https://github.com/Project-Inkwell/forgefpga-flow.git "$TOOLS/forgefpga-flow"
fi

echo "==> [2/3] Setting up Python venv with yowasp-yosys..."
if [[ ! -x "$TOOLS/.venv/bin/yowasp-yosys" ]]; then
    python3 -m venv "$TOOLS/.venv"
    "$TOOLS/.venv/bin/pip" install --upgrade pip
    "$TOOLS/.venv/bin/pip" install yowasp-yosys==0.71.0.0.post1285
    ln -sf "$TOOLS/.venv/bin/yowasp-yosys" "$TOOLS/.venv/bin/yosys"
fi

echo "==> [3/3] Building nextpnr-himbaechel for SLG47910..."
if [[ ! -x "$TOOLS/forgefpga-flow/build/native/bin/nextpnr-himbaechel" ]]; then
    "$TOOLS/forgefpga-flow/install-native.sh"
fi

echo "Done! Verify with: make fpga-sim && make fpga"

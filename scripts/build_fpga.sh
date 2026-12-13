#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
FLOW="$ROOT/tools/forgefpga-flow"
VENV="$ROOT/tools/.venv/bin"
OUT="$ROOT/fpga/build"
PINS="$ROOT/fpga/pins/shrike_fi.pcf"
TOP="shrike_la_top"

mkdir -p "$OUT"

export PATH="$FLOW/build/native/bin:$VENV:$PATH"
export LD_LIBRARY_PATH="$ROOT/tools/sysroot/usr/lib/x86_64-linux-gnu${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export FORGEFPGA="$FLOW/db"

# Generate synth.ys with paths relative to $ROOT (required by yowasp-yosys WASI sandbox)
cd "$ROOT"
ys=$(<"$FLOW/synth/synth.ys")
ys=${ys//@TOP@/"$TOP"}
ys=${ys//@SOURCES@/"\"fpga/src/shrike_la_top.v\""}
ys=${ys//@SYNTH@/"tools/forgefpga-flow/synth"}
ys=${ys//netlist.json/"fpga/build/netlist.json"}
printf '%s\n' "$ys" > "$OUT/synth.ys"

echo "==> [1/4] Synthesizing $TOP with yowasp-yosys..."
yowasp-yosys -s "fpga/build/synth.ys" > "$OUT/yosys.log" 2>&1

echo "==> [2/4] Running nextpnr-himbaechel (SLG47910)..."
cd "$OUT"
TOOLS="$FLOW/tools"
CHIPDB="$FLOW/db/slg47910/graph.json"
SPEED_CORNER="ss0p99v85c_RCworst"

for seed in 2 3 4 1; do
    : > tools.log
    if timeout "${NEXTPNR_TIMEOUT:-60}" nextpnr-himbaechel \
        --device slg47910 \
        -o pins="$PINS" \
        -o placement=placement_raw.json \
        -o routing=routing_raw.json \
        --json netlist.json \
        -o speed="$SPEED_CORNER" \
        --freq 25 \
        --timing-allow-fail \
        --seed "$seed" > nextpnr.log 2>&1 \
        && python3 "$TOOLS/hb_emit.py" "$CHIPDB" placement_raw.json routing_raw.json placement.json routing.json 2> tools.log \
        && python3 "$TOOLS/route_bits.py" routing.json -o route.bin --lut-inputs lut_inputs.json 2>> tools.log; then
        break
    fi
    if [[ $seed == 1 ]]; then
        echo "ERROR: nextpnr/routing failed after all seeds" >&2
        tail -30 nextpnr.log
        cat tools.log
        exit 1
    fi
done

echo "==> [3/4] Packing SLG47910 SPI bitstream..."
python3 "$TOOLS/emit_sdc.py" placement.json -o placed.sdc --lut-inputs lut_inputs.json
python3 "$TOOLS/pack.py" placed.sdc -o bitstream.bin --route-template route.bin --mcu bitstream_mcu.bin > pack.log
python3 "$TOOLS/mcu_image.py" bitstream_mcu.bin bitstream_spi.bin

echo "==> [4/4] Build summary:"
grep -E 'Unmapped|Coverage' pack.log || true
grep -aE 'Device utilisation|SLG_|Max frequency' nextpnr.log | tail -n 20 || true
ls -lh "$OUT/bitstream_spi.bin"

#!/bin/sh
# Regression probe: u64 array index scaling (sect/local/pointer-cast).
# Builds wand2c if needed, compiles the probe, and runs it.
set -eu
cd "$(dirname "$0")/.."
WAND2C="${WAND2C:-./target/release/wand2c}"
if [ ! -x "$WAND2C" ]; then
    cargo build --release
fi
OUT="$(mktemp -d)"
trap 'rm -rf "$OUT"' EXIT
"$WAND2C" -fp -o "$OUT/u64_index_probe" probes/u64_index_probe.w
"$OUT/u64_index_probe"

#!/bin/sh
# Opt-in hosted P46/jmpto linkage prototype.
# WAND2C=/path/to/wand2c ./hosted_jmpto_run.sh
set -eu

DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
WAND2C=${WAND2C:-$ROOT/target/release/wand2c}
CC=${CC:-cc}

WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT INT TERM

cd "$DIR"

# Static output must reject an unresolved dynamic jmpto with a clear message.
set +e
"$WAND2C" host.w -fp -o "$WORK/host.exe" > "$WORK/fp.log" 2>&1
fp_status=$?
set -e
if [ "$fp_status" -eq 0 ]; then
    echo "expected -fp to reject dynamic jmpto, but it succeeded" >&2
    exit 1
fi
if ! grep -q '__wand_jmpto_loader' "$WORK/fp.log"; then
    echo "-fp failure did not mention __wand_jmpto_loader" >&2
    cat "$WORK/fp.log" >&2
    exit 1
fi

# A different output name keeps the compiler from inlining the local worker
# source; this example exercises the hosted dynamic loader path.
"$WAND2C" worker.w -fw -o worker_module.wexp
"$WAND2C" host.w -p46 -o "$WORK/host.o"

"$CC" -std=c11 -Wall -Wextra -Werror \
    -I"$ROOT/include" \
    "$ROOT/src/loader/p46_loader.c" "$WORK/host.o" \
    -o "$WORK/hosted_jmpto"

# argc is 1 for this invocation: (1 + 21) * 3 = 66.
set +e
"$WORK/hosted_jmpto"
status=$?
set -e
if [ "$status" -ne 66 ]; then
    echo "expected exit 66, got $status" >&2
    exit 1
fi

echo "hosted jmpto OK (exit $status)"

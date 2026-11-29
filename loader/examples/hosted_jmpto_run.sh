#!/bin/sh
# Opt-in hosted P46/jmpto linkage prototype.
# WAND2C=/path/to/wand2c ./hosted_jmpto_run.sh
set -eu

DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
WAND2C=${WAND2C:-$ROOT/target/release/wand2c}
CC=${CC:-cc}
OBJCOPY=${OBJCOPY:-objcopy}

WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT INT TERM

cd "$DIR"

# A different output name keeps the compiler from inlining the local worker
# source; this example exercises the hosted dynamic loader path.
"$WAND2C" worker.w -fw -o worker_module.wexp
"$WAND2C" host.w -fo -o "$WORK/host.o"
"$OBJCOPY" --redefine-sym main=wand_generated_main "$WORK/host.o" "$WORK/host_renamed.o"

"$CC" -std=c11 -Wall -Wextra -Werror \
    -I"$ROOT/include" \
    hosted_main.c "$ROOT/src/loader/p46_loader.c" "$WORK/host_renamed.o" \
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

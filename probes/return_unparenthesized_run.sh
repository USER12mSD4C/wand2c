#!/bin/bash
# Regression: `return expr;` (unparenthesized) must return expr, not 0.
# The buggy parser emitted a bare `mov $0,%eax; ret` with no call for
# unparenthesized return expressions.  This checks main actually calls
# addone and does not contain the bogus zero return.
set -e
here="$(cd "$(dirname "$0")" && pwd)"
WAND="${WAND:-$here/../target/release/wand2c}"
out="$(mktemp -d)"
trap 'rm -rf "$out"' EXIT
"$WAND" "$here/return_unparenthesized.w" -fo -o "$out/p.o"
objdump -d "$out/p.o" > "$out/p.asm"
main="$(sed -n '/<main>:/,/^$/p' "$out/p.asm")"
if echo "$main" | grep -q "call" && ! echo "$main" | grep -qE "mov +\$0x0,%e?ax"; then
    echo "PASS: unparenthesized return calls addone and returns its value"
    exit 0
fi
echo "FAIL: unparenthesized return looks like a bare return 0"
exit 1
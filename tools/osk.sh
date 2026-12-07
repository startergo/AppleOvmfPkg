#!/bin/bash
# Print the Apple OSK for QEMU's isa-applesmc (64 characters, no newline) on stdout; the source goes to stderr.
#   1. $APPLE_OVMF_OSK, if set: path to a file holding the key
#   2. this Mac's own SMC (Intel Macs), via tools/osk-from-smc.c (built on first use into out/)
#   3. vm/osk.txt of the main checkout (Apple silicon hosts, whose SMC has no OSK)
# The key is never written anywhere by this script. Keep vm/osk.txt out of git (vm/ is ignored).
set -uo pipefail
SRC="$(cd "$(dirname "$0")/.." && pwd -P)"
# Worktrees (wt/<task>) share vm/ with the main checkout.
MAIN="$(cd "$SRC" && cd "$(git rev-parse --git-common-dir 2>/dev/null || echo .git)/.." 2>/dev/null && pwd -P)" || MAIN="$SRC"

if [ -n "${APPLE_OVMF_OSK:-}" ]; then
  file="$APPLE_OVMF_OSK"
else
  bin="$SRC/out/osk-from-smc"
  if [ ! -x "$bin" ] || [ "$SRC/tools/osk-from-smc.c" -nt "$bin" ]; then
    mkdir -p "$SRC/out"
    # Universal (x86_64 + arm64): the binary built on an Apple silicon Mac can be copied to an Intel Mac, the only
    # kind whose SMC holds the OSK. Older toolchains without an arm64 SDK fall back to a native build.
    clang -O2 -Wall -Wno-multichar -arch x86_64 -arch arm64 -mmacosx-version-min=10.13 -o "$bin" \
      "$SRC/tools/osk-from-smc.c" -framework IOKit >/dev/null 2>&1 ||
    clang -O2 -Wall -Wno-multichar -o "$bin" "$SRC/tools/osk-from-smc.c" -framework IOKit >/dev/null 2>&1 || bin=""
  fi
  if [ -n "$bin" ] && key="$("$bin" 2>/dev/null)" && [ ${#key} = 64 ]; then
    echo "osk: from host SMC" >&2
    printf %s "$key"
    exit 0
  fi
  file="$SRC/vm/osk.txt"; [ -f "$file" ] || file="$MAIN/vm/osk.txt"
fi
[ -f "$file" ] || { echo "osk: host SMC has no OSK and $file does not exist" >&2; exit 1; }
key="$(cat "$file")"
[ ${#key} = 64 ] || { echo "osk: $file does not hold a 64-character key" >&2; exit 1; }
echo "osk: from $file" >&2
printf %s "$key"

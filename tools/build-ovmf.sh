#!/bin/bash
# Build the firmware (X64) from the repo or worktree this script lives in. Toolchain: XCODE5 on macOS, GCC on
# Linux; TOOLCHAIN= overrides.
#   tools/build-ovmf.sh [DEBUG|RELEASE] [extra edk2 build args...]
# Platform: AppleOvmfPkg/AppleOvmfPkgX64.dsc when it exists, else stock OvmfPkg/OvmfPkgX64.dsc.
# Output:   Build/<platform>/<TARGET>_<TOOLCHAIN>/FV/OVMF.fd (also copied to out/OVMF-<TARGET>.fd)
# Base tree: acidanthera audk (edk2 fork OpenCorePkg is built against), set up by ../OpenCorePkg/build_oc.tool in
# ../OpenCorePkg/UDK (contains OpenCorePkg as UDK/OpenCorePkg -> ..), next to the main checkout. Shared, read-only.
set -euo pipefail
TARGET="${1:-DEBUG}"; shift || true
SRC="$(cd "$(dirname "$0")/.." && pwd -P)"
MAIN="$(cd "$SRC" && cd "$(git rev-parse --git-common-dir 2>/dev/null || echo .git)/.." 2>/dev/null && pwd -P)" || MAIN="$SRC"
UDK="${APPLE_OVMF_UDK:-$MAIN/../OpenCorePkg/UDK}"
HOST_OS="$(uname -s)"
case "$HOST_OS" in Darwin) TC_DEFAULT=XCODE5;; *) TC_DEFAULT=GCC;; esac
TOOLCHAIN="${TOOLCHAIN:-$TC_DEFAULT}"
# GCC on a non-x86_64 Linux host (e.g. Asahi Linux on Apple silicon): use the x86_64 cross compiler when present.
if [ "$TOOLCHAIN" = GCC ] && [ "$(uname -m)" != x86_64 ] && [ -z "${GCC_BIN:-}" ] && command -v x86_64-linux-gnu-gcc >/dev/null; then
  export GCC_BIN=x86_64-linux-gnu-   # audk tools_def: GCC_X64_PREFIX = ENV(GCC_BIN)
fi
JOBS="${MGL_JOBS:-$(getconf _NPROCESSORS_ONLN 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 4)}"
# edk2 cannot build in a path containing spaces ("Apple OvmfPkg"): build through a space-free symlink.
WS="$SRC"
case "$SRC" in *" "*) WS="/tmp/aovmf-$(printf %s "$SRC" | shasum | cut -c1-8)"; ln -sfn "$SRC" "$WS";; esac
# Homebrew binutils (GNU ar/ranlib) earlier in PATH produce archives Apple ld rejects ("not 8-byte aligned").
[ "$HOST_OS" = Darwin ] && export PATH="/usr/bin:/bin:/usr/sbin:/sbin:/opt/homebrew/bin:/usr/local/bin:$PATH"
export WORKSPACE="$WS" EDK_TOOLS_PATH="$UDK/BaseTools" PYTHON_COMMAND="${PYTHON_COMMAND:-python3}"
export PACKAGES_PATH="$WS:$UDK"
export CONF_PATH="$WS/Conf"; mkdir -p "$CONF_PATH"
cd "$UDK"; set +u; . ./edksetup.sh BaseTools >/dev/null; set -u; cd "$WS"
# Xcode 26 clang: new -Wcast-function-type-mismatch trips -Werror in CryptoPkg (OpenSSL pem callback).
[ "$TOOLCHAIN" != XCODE5 ] || grep -q "Wno-cast-function-type-mismatch" "$CONF_PATH/tools_def.txt" || \
  perl -pi -e 's/^([A-Z]+_XCODE5_(X64|IA32)_CC_FLAGS[[:space:]]*=.*-Wextra)/\1 -Wno-cast-function-type-mismatch -Wno-unknown-warning-option/' "$CONF_PATH/tools_def.txt"
DSC=OvmfPkg/OvmfPkgX64.dsc; [ -f AppleOvmfPkg/AppleOvmfPkgX64.dsc ] && DSC=AppleOvmfPkg/AppleOvmfPkgX64.dsc
build -a X64 -t "$TOOLCHAIN" -b "$TARGET" -p "$DSC" -n "$JOBS" \
  -D SMM_REQUIRE=FALSE -D SECURE_BOOT_ENABLE=FALSE "$@"
FV="$(dirname "$(ls -t "$WS"/Build/*/"${TARGET}_${TOOLCHAIN}"/FV/OVMF.fd | head -1)")"
mkdir -p "$WS/out"; for f in OVMF OVMF_CODE OVMF_VARS; do cp "$FV/$f.fd" "$WS/out/$f-$TARGET.fd"; done; ls -la "$WS"/out/*-"$TARGET".fd

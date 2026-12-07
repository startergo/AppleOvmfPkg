#!/bin/bash
# Run the build workflow (.github/workflows/build.yml) in a fresh clone: no cache, nothing published.
#   tools/ci/ci-local.sh [REF]       REF: branch, tag or commit (default master)
# Env: REPO (default: the checkout this script is in; in the Tart VM a git bundle), CI (work dir, default
# $HOME/aovmf-ci), OUT (where artifacts/ and steps.log are copied at the end, optional).
# Steps log to $CI/<step>.log; $CI/steps.log has the summary; the run stops at the first failing step.
set -u
REF=${1:-master}
CI=${CI:-$HOME/aovmf-ci}
REPO=${REPO:-$(cd "$(dirname "$0")/../.." && pwd -P)}
rm -rf "$CI"; mkdir -p "$CI"
finish() {
  if [ -n "${OUT:-}" ]; then mkdir -p "$OUT"; cp "$CI"/*.log "$OUT"/ 2>/dev/null; [ -d "$CI/artifacts" ] && cp -R "$CI/artifacts" "$OUT"/; fi
}
step() {  # step NAME CMD...
  local n=$1; shift; local t0; t0=$(date +%s)
  echo "=== $n ($(date +%T))" | tee -a "$CI/steps.log"
  if ( "$@" ) >"$CI/$n.log" 2>&1; then
    echo "    ok $(( $(date +%s)-t0 )) s" | tee -a "$CI/steps.log"
  else
    echo "    FAILED $(( $(date +%s)-t0 )) s - tail of $n.log:" | tee -a "$CI/steps.log"
    tail -30 "$CI/$n.log" | tee -a "$CI/steps.log"; echo "=== CI FAILED" | tee -a "$CI/steps.log"; finish; exit 1
  fi
}
step 00-checkout git clone -q "$REPO" "$CI/src"
cd "$CI/src" || exit 1
step 01-ref git checkout -q "$REF"
echo "    commit $(git rev-parse --short HEAD) $(git log -1 --format=%s | cut -c1-70)" | tee -a "$CI/steps.log"
step 02-host bash -c 'sw_vers; xcodebuild -version; uname -m; sysctl -n machdep.cpu.brand_string'
step 03-toolchain tools/ci/setup-toolchain.sh "$CI/OpenCorePkg"
step 04-build-debug env APPLE_OVMF_UDK="$CI/OpenCorePkg/UDK" tools/build-ovmf.sh DEBUG
step 05-build-release env APPLE_OVMF_UDK="$CI/OpenCorePkg/UDK" tools/build-ovmf.sh RELEASE
step 06-artifacts bash -c 'set -e; A="'"$CI"'/artifacts"; mkdir -p "$A"; cp out/*.fd "$A"/
  { echo "commit $(git rev-parse HEAD)"; echo "date $(date -u +%FT%TZ)"; sw_vers | tr "\t" " "; xcodebuild -version | tr "\n" " "; echo
    grep -E "^(OC_REV|AUDK_REV|MTOC_VERSION)=" tools/ci/setup-toolchain.sh | cut -d" " -f1; } > "$A/MANIFEST.txt"
  ( cd "$A" && shasum -a 256 *.fd > SHA256SUMS ); cat "$A/SHA256SUMS"'
echo "=== CI OK" | tee -a "$CI/steps.log"
finish

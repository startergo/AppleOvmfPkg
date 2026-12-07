#!/bin/bash
# Local CI: run tools/ci/ci-local.sh in a throwaway macOS VM (Tart) on the CI volume.
#   tools/ci/tart-ci.sh [REF]        REF default master; results in $CI_VOL/aovmf/runs/<date>-<commit>/
# Each run clones a new VM from the cached Cirrus Labs image (APFS clone, no copy), passes the repository in as a
# git bundle through a shared folder, runs the workflow steps inside, copies logs and artifacts back and deletes
# the VM. Env: CI_VOL (default /Volumes/CI), TART_IMAGE (default ghcr.io/cirruslabs/macos-sequoia-xcode:latest),
# CPUS (8), MEM_MB (8192), KEEP_VM=1 to keep the VM for inspection.
set -euo pipefail
REF=${1:-master}
SRC="$(cd "$(dirname "$0")/../.." && pwd -P)"
CI_VOL=${CI_VOL:-/Volumes/CI}
export TART_HOME="$CI_VOL/tart"
IMAGE=${TART_IMAGE:-ghcr.io/cirruslabs/macos-sequoia-xcode:latest}
[ -d "$CI_VOL" ] || { echo "tart-ci: $CI_VOL is not mounted" >&2; exit 2; }
command -v tart >/dev/null || { echo "tart-ci: tart not found" >&2; exit 2; }
COMMIT=$(git -C "$SRC" rev-parse --short "$REF")
RUN="$(date +%Y%m%d-%H%M%S)-$COMMIT"
SHARE="$CI_VOL/aovmf/share"; OUTDIR="$CI_VOL/aovmf/runs/$RUN"; VM="aovmf-ci-$RUN"
mkdir -p "$SHARE" "$OUTDIR"
rm -f "$SHARE"/*.bundle "$SHARE"/ci-local.sh
git -C "$SRC" bundle create -q "$SHARE/aovmf.bundle" --all
cp "$SRC/tools/ci/ci-local.sh" "$SHARE/"
log() { echo "[$(date +%T)] $*" | tee -a "$OUTDIR/host.log"; }
log "run $RUN: $REF = $(git -C "$SRC" rev-parse HEAD) in VM $VM ($IMAGE)"
tart clone "$IMAGE" "$VM"
tart set "$VM" --cpu "${CPUS:-8}" --memory "${MEM_MB:-8192}"
cleanup() {
  tart stop "$VM" >/dev/null 2>&1 || true
  [ "${KEEP_VM:-0}" = 1 ] && log "VM kept: TART_HOME=$TART_HOME tart run $VM" || tart delete "$VM" >/dev/null 2>&1 || true
}
trap cleanup EXIT
tart run "$VM" --no-graphics --dir="aovmf:$SHARE" >"$OUTDIR/tart-run.log" 2>&1 &
for i in $(seq 1 120); do tart exec "$VM" true >/dev/null 2>&1 && break; sleep 5; done
tart exec "$VM" true >/dev/null 2>&1 || { log "VM did not come up"; exit 1; }
log "VM up; running the workflow steps"
G="/Volumes/My Shared Files/aovmf"
set +e
tart exec "$VM" /bin/bash -lc "export REPO='$G/aovmf.bundle' OUT='$G/out-$RUN'; bash '$G/ci-local.sh' '$REF'" 2>&1 | tee -a "$OUTDIR/host.log"
rc=${PIPESTATUS[0]}
set -e
if [ -d "$SHARE/out-$RUN" ]; then cp -R "$SHARE/out-$RUN"/. "$OUTDIR"/; rm -rf "$SHARE/out-$RUN"; fi
if grep -q '^=== CI OK' "$OUTDIR/steps.log" 2>/dev/null; then r=PASS; else r=FAIL; fi
echo "$RUN $r $(git -C "$SRC" rev-parse HEAD)" >> "$CI_VOL/aovmf/history.log"
ln -sfn "runs/$RUN" "$CI_VOL/aovmf/latest"
log "result $r (exit $rc): $OUTDIR"
[ "$r" = PASS ]

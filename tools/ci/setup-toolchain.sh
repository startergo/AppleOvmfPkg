#!/bin/bash
# Set up the pinned edk2 tree the firmware is built against, the way OpenCorePkg's build_oc.tool (ocbuild
# efibuild.sh) does it, but at fixed revisions instead of audk master:
#   DEST/            acidanthera/OpenCorePkg at OC_REV
#   DEST/UDK/        acidanthera/audk at AUDK_REV, OpenCorePkg submodule discarded, other submodules,
#                    OpenCorePkg/Patches/* applied, BaseTools built, UDK/OpenCorePkg -> ..
# plus the host tools efibuild installs when missing: nasm, iasl (ocbuild prebuilt), mtoc 1.0.3 (ocmtoc).
#   tools/ci/setup-toolchain.sh [DEST]          default DEST: ../OpenCorePkg next to this checkout
# Idempotent: a DEST/UDK/UDK.ready stamp with the same revisions is reused.
set -euo pipefail
OC_REV=85cfe718d59852d6320cbaacfa3e828c09c1dfe4     # master 2026-12-13, includes 3b273da4 (OpenHfsPlus: files in more than 8 fragments)
AUDK_REV=dfd5516702b4911f1fc1919a429d637b456df913   # audk master the local UDK was cloned at
MTOC_VERSION=1.0.3
SRC="$(cd "$(dirname "$0")/../.." && pwd -P)"
DEST="${1:-$SRC/../OpenCorePkg}"
STAMP="oc=$OC_REV audk=$AUDK_REV"

need_tools() {
  if ! nasm -v 2>/dev/null | grep -q 'NASM version' || nasm -v | grep -q Apple; then
    echo "installing nasm (ocbuild prebuilt)"
    ( cd /tmp && rm -rf nasm-* && curl -fsSLO https://github.com/acidanthera/ocbuild/raw/master/external/nasm-mac64.zip &&
      z=$(cat nasm-mac64.zip) && curl -fsSLO -g "https://github.com/acidanthera/ocbuild/raw/master/external/$z" &&
      unzip -q "$z" 'nasm*/nasm' 'nasm*/ndisasm' && sudo mkdir -p /usr/local/bin && sudo mv nasm*/nasm nasm*/ndisasm /usr/local/bin/ )
  fi
  if ! iasl -v >/dev/null 2>&1; then
    echo "installing iasl (ocbuild prebuilt)"
    ( cd /tmp && rm -rf iasl iasl-macosx.zip && curl -fsSLO https://github.com/acidanthera/ocbuild/raw/master/external/iasl-macosx.zip &&
      z=$(cat iasl-macosx.zip) && curl -fsSLO -g "https://github.com/acidanthera/ocbuild/raw/master/external/$z" &&
      unzip -q "$z" iasl && sudo mkdir -p /usr/local/bin && sudo mv iasl /usr/local/bin/ )
  fi
  if [ "$(mtoc --version 2>/dev/null)" != "$MTOC_VERSION" ]; then
    echo "installing mtoc $MTOC_VERSION (ocmtoc)"
    ( cd /tmp && rm -f mtoc "ocmtoc-$MTOC_VERSION-RELEASE.zip" &&
      curl -fsSLO "https://github.com/acidanthera/ocmtoc/releases/download/$MTOC_VERSION/ocmtoc-$MTOC_VERSION-RELEASE.zip" &&
      unzip -q "ocmtoc-$MTOC_VERSION-RELEASE.zip" mtoc && sudo mkdir -p /usr/local/bin && sudo cp mtoc /usr/local/bin/mtoc )
  fi
  echo "tools: $(nasm -v | head -1) | iasl $(iasl -v 2>&1 | sed -n 's/.*version //p' | head -1) | mtoc $(mtoc --version)"
}

need_tools
if [ -f "$DEST/UDK/UDK.ready" ] && [ "$(cat "$DEST/UDK/UDK.ready")" = "$STAMP" ]; then
  echo "toolchain ready: $DEST ($STAMP)"; exit 0
fi
rm -rf "$DEST"
git clone -q https://github.com/acidanthera/OpenCorePkg "$DEST"
git -C "$DEST" checkout -q "$OC_REV"
git clone -q https://github.com/acidanthera/audk "$DEST/UDK"
cd "$DEST/UDK"
git checkout -q "$AUDK_REV"
git config user.name ocbuild; git config user.email ocbuild@acidanthera.local; git config commit.gpgsign false
git rm -q OpenCorePkg && git commit -qm "Discarded submodules"
git submodule update --init --recommend-shallow -q
for p in ../Patches/*; do git apply --ignore-whitespace "$p"; git add .; git commit -qm "Applied patch $p"; done
ln -sfn .. OpenCorePkg   # before BaseTools: ImageTool includes OpenCorePkg/User/Include (UserFile.h)
make -C BaseTools -j"$(sysctl -n hw.ncpu)" >/dev/null
echo "$STAMP" > UDK.ready
echo "toolchain ready: $DEST ($STAMP)"

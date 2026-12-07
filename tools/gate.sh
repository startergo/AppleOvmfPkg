#!/bin/bash
# Verification gate: build the firmware, boot the pristine guest with it (no OpenCore), report the
# furthest boot milestone reached.
#   tools/gate.sh [--no-build] [SECONDS=900]
# Milestones (text only):
#   M1 firmware reached BDS                        run/ovmf-debug.log has "[Bds]"
#   M2 macOS boot.efi started                      run/ovmf-debug.log has "boot.efi" (the firmware should DEBUG-log the
#                                                  path of every image it starts, e.g. "...\CoreServices\boot.efi")
#   M3 kernel running                              run/serial.log has "Darwin Kernel Version"
#   M4 root filesystem mounted                     run/serial.log has "BSD root:"
#   M5 SMC/DSMOS ok (Finder/Dock can decrypt)      run/serial.log has "DSMOS has arrived"
#   M6 userland up                                 run/serial.log has "launchd" and no "panic(" afterwards
# Kernel lines on serial need boot-args with "-v serial=3" (+ "debug=0x..." if wanted) in the firmware's
# default NVRAM. run/screen.png (the desktop) is checked separately: a log line is not a visual result.
set -uo pipefail
SRC="$(cd "$(dirname "$0")/.." && pwd -P)"; cd "$SRC"
BUILD=1; [ "${1:-}" = --no-build ] && { BUILD=0; shift; }
SECS="${1:-900}"
if [ $BUILD = 1 ]; then
  echo "=== build (log: run/build.log)"; mkdir -p run
  tools/build-ovmf.sh DEBUG > run/build.log 2>&1 || { echo "BUILD FAILED"; grep -E " error|Error|Failed" run/build.log | head -20; exit 1; }
fi
echo "=== boot (up to ${SECS}s)"; tools/run-guest.sh "$SECS"
m=0; D=run/ovmf-debug.log; S=run/serial.log
grep -q "\[Bds\]" $D 2>/dev/null && m=1
[ $m = 1 ] && grep -qi "boot\.efi" $D && m=2
[ $m = 2 ] && grep -q "Darwin Kernel Version" $S 2>/dev/null && m=3
[ $m = 3 ] && grep -q "BSD root:" $S && m=4
[ $m = 4 ] && grep -q "DSMOS has arrived" $S && m=5
[ $m = 5 ] && grep -q "launchd" $S && ! grep -q "panic(" $S && m=6
echo "=== MILESTONE M$m"
grep -n "panic(\|Kernel trap\|ASSERT\|!!!! \|Still waiting for root" $S $D 2>/dev/null | head -15
echo "--- last firmware lines"; tail -n 8 $D 2>/dev/null | cut -c1-200
echo "--- last serial lines";   tail -n 15 $S 2>/dev/null | cut -c1-200

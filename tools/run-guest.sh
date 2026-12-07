#!/bin/bash
# Boot the macOS guest headless under QEMU with a firmware image, logging everything to run/.
# The host is detected: hardware acceleration (HVF on an Intel Mac, KVM on x86_64 Linux) when the host and the
# QEMU binary support it, else TCG. ACCEL=tcg|hvf|kvm and CPU=<-cpu value> override the choice.
#   tools/run-guest.sh [SECONDS=900] [CODE_FD] [VARS_FD]
# Defaults: out/OVMF_CODE-DEBUG.fd + out/OVMF_VARS-DEBUG.fd from tools/build-ovmf.sh.
# Disk: a fresh qcow2 overlay (run/disk.qcow2) on the shared read-only base image, so every run starts
# from the same pristine install. KEEP_DISK=1 / KEEP_VARS=1 reuse the previous run's disk / NVRAM.
# EXTRA="..." appends QEMU args. No OpenCore disk is ever attached: the firmware must boot macOS itself.
# Outputs: run/ovmf-debug.log (firmware DEBUG via port 0x402), run/serial.log (COM1: kernel with
# serial boot-arg), run/qemu.log, run/screen.png (screenshot at the end), run/summary.txt
set -uo pipefail
SRC="$(cd "$(dirname "$0")/.." && pwd -P)"; cd "$SRC"
# Worktrees (wt/<task>) share vm/ with the main checkout; sibling projects are found next to it.
MAIN="$(cd "$SRC" && cd "$(git rev-parse --git-common-dir 2>/dev/null || echo .git)/.." 2>/dev/null && pwd -P)" || MAIN="$SRC"
SECS="${1:-900}"; CODE="${2:-out/OVMF_CODE-DEBUG.fd}"; VARS_TPL="${3:-out/OVMF_VARS-DEBUG.fd}"
BASE="${APPLE_OVMF_BASE_DISK:-$MAIN/vm/fresh-setup.qcow2}"   # never written (a fresh overlay each run): the never-booted InstaDMG 10.6.8 image (vm/base-sl1068-fresh.qcow2) after one Setup Assistant; vm/base-sl1068.qcow2 = the older install
OSK="$("$SRC/tools/osk.sh")" || exit 2   # host SMC on Intel Macs, else vm/osk.txt (or $APPLE_OVMF_OSK)
# QEMU: the patched build (../VMqemu3d QEMU with patches 0016, 0020, plus qemu-patches/0054 MONITOR/MWAIT and 0052 x87;
# docs/qemu-mwait.md) when it exists, else qemu-system-x86_64 from PATH. The patches matter for TCG only.
if [ -z "${QEMU:-}" ]; then
  QEMU="$MAIN/../qemu-mwait/prefix/bin/qemu-system-x86_64"
  [ -x "$QEMU" ] || QEMU="$(command -v qemu-system-x86_64 || true)"
fi
[ -n "$QEMU" ] && [ -x "$QEMU" ] || { echo "no QEMU: set QEMU= or install qemu-system-x86_64"; exit 2; }
QEMU_IMG="$(dirname "$QEMU")/qemu-img"; [ -x "$QEMU_IMG" ] || QEMU_IMG="$(command -v qemu-img || true)"
[ -n "$QEMU_IMG" ] || { echo "no qemu-img next to $QEMU or in PATH"; exit 2; }
# Host detection. Under Rosetta uname -m says x86_64, so Apple silicon is checked with hw.optional.arm64.
HOST_OS="$(uname -s)"; HOST_ARCH="$(uname -m)"
[ "$HOST_OS" = Darwin ] && [ "$(sysctl -n hw.optional.arm64 2>/dev/null || echo 0)" = 1 ] && HOST_ARCH=arm64
ACCELS="$("$QEMU" -accel help 2>/dev/null)"
has_accel() { printf '%s\n' "$ACCELS" | grep -qx "$1"; }
if [ -z "${ACCEL:-}" ]; then
  ACCEL=tcg
  if [ "$HOST_ARCH" = x86_64 ]; then
    if [ "$HOST_OS" = Darwin ] && [ "$(sysctl -n kern.hv_support 2>/dev/null || echo 0)" = 1 ] && has_accel hvf; then ACCEL=hvf
    elif [ "$HOST_OS" = Linux ] && [ -r /dev/kvm ] && [ -w /dev/kvm ] && has_accel kvm; then ACCEL=kvm; fi
  fi
fi
has_accel "$ACCEL" || { echo "$QEMU does not support accel=$ACCEL (it has: $(printf '%s\n' "$ACCELS" | tail -n +2 | tr '\n' ' '))"; exit 2; }
# CPU: the same Penryn model in every mode, so the guest sees the same CPU. Under TCG the TSC is set to 1.2 GHz
# (patch 0020; stock TCG's ~1 GHz sits at 10.6's slow-TSC threshold); with HVF/KVM the guest gets the host's TSC.
CPU_BASE="Penryn,vendor=GenuineIntel,+ssse3,+sse4.1,+sse4.2,+monitor"
[ "$ACCEL" = tcg ] && CPU_BASE="$CPU_BASE,tsc-frequency=1200000000"
CPU="${CPU:-$CPU_BASE}"
echo "host: $HOST_OS $HOST_ARCH; accel=$ACCEL; qemu: $QEMU"
# Patch 0016 (../VMqemu3d): vCPU threads at user-interactive QoS so a preempted BQL holder gets a core back
# first; without it a loaded host can stall a vCPU >250 ms and 10.6 panics "TLB invalidation IPI timeout".
export QEMU_VCPU_QOS="${QEMU_VCPU_QOS:-1}"
# Mac identity (Fusion's reflectHost, done outside the firmware): APPLE_OVMF_IDENTITY=host reads the Intel host,
# else vm/identity.txt; any other value is a key=value file. Unset = the firmware's own virtual identity.
IDARGS=()
if [ -n "${APPLE_OVMF_IDENTITY:-}" ]; then
  idout="$("$SRC/tools/identity-from-host.sh" --qemu "$APPLE_OVMF_IDENTITY")" || exit 2
  while IFS= read -r a; do [ -n "$a" ] && IDARGS+=("$a"); done <<< "$idout"
fi
[ -f "$CODE" ] || { echo "no firmware $CODE (run tools/build-ovmf.sh)"; exit 2; }
mkdir -p run; rm -f run/ovmf-debug.log run/serial.log run/qemu.log run/screen.* run/summary.txt run/qmp.sock run/milestones.txt
[ "${KEEP_VARS:-0}" = 1 ] && [ -f run/vars.fd ] || { rm -f run/vars.fd; cp "$VARS_TPL" run/vars.fd && chmod u+w run/vars.fd; }   # the template may be a read-only frozen copy
[ "${KEEP_DISK:-0}" = 1 ] && [ -f run/disk.qcow2 ] || { rm -f run/disk.qcow2; "$QEMU_IMG" create -q -f qcow2 -F qcow2 -b "$BASE" run/disk.qcow2; }
# CPUID.1:ECX[31] (hypervisor present, shown as "VMM" in the 10.6 kernel's CPU features line) is set by QEMU, as by
# Fusion. APPLE_OVMF_HIDE_HV=1 clears it (-cpu ...,-hypervisor), like Fusion's hypervisor.cpuid.v0 = "FALSE". Default: bit set (hypervisor shown).
HVOPT=""; [ "${APPLE_OVMF_HIDE_HV:-0}" = 1 ] && HVOPT=",-hypervisor"
start=$(date +%s)
"$QEMU" -name applevm -machine q35,accel=$ACCEL -m 4096 -smp 2,sockets=1,cores=2,threads=1 \
  -cpu "${CPU}${HVOPT}" \
  -device isa-applesmc,osk="$OSK" \
  -drive if=pflash,format=raw,unit=0,readonly=on,file="$CODE" \
  -drive if=pflash,format=raw,unit=1,file=run/vars.fd \
  -device ich9-ahci,id=sata -drive id=hd0,if=none,format=qcow2,file=run/disk.qcow2 -device ide-hd,bus=sata.0,drive=hd0 \
  -vga std -usb -device usb-kbd -device usb-tablet -netdev user,id=n0 -device e1000-82545em,netdev=n0 \
  -display none -debugcon file:run/ovmf-debug.log -global isa-debugcon.iobase=0x402 \
  -serial file:run/serial.log -qmp unix:run/qmp.sock,server,nowait -no-reboot ${IDARGS[@]+"${IDARGS[@]}"} ${EXTRA:-} > run/qemu.log 2>&1 &
QPID=$!
# Boot timing: seconds from QEMU start until each milestone line first appears (run/milestones.txt).
( t0=$(date +%s); got=""
  while kill -0 $QPID 2>/dev/null; do
    for m in "M1|run/ovmf-debug.log|\[Bds\]" "M2|run/ovmf-debug.log|boot\.efi" "M3|run/serial.log|Darwin Kernel Version" \
             "M4|run/serial.log|BSD root:" "M5|run/serial.log|DSMOS has arrived" "M6|run/serial.log|launchd\[1\] has started"; do
      k=${m%%|*}; r=${m#*|}; f=${r%%|*}; pat=${r#*|}
      case " $got " in *" $k "*) continue;; esac
      grep -q "$pat" "$f" 2>/dev/null && { echo "$k $(( $(date +%s) - t0 ))s" >> run/milestones.txt; got="$got $k"; }
    done
    sleep 2
  done ) &
for i in $(seq 1 "$SECS"); do kill -0 $QPID 2>/dev/null || break; sleep 1; done
alive=0; kill -0 $QPID 2>/dev/null && alive=1
if [ $alive = 1 ]; then
  python3 - <<'PY'
import socket, json, time
s = socket.socket(socket.AF_UNIX); s.connect("run/qmp.sock"); f = s.makefile("rw")
def cmd(c, **a):
    f.write(json.dumps({"execute": c, "arguments": a} if a else {"execute": c}) + "\n"); f.flush()
    while True:
        r = json.loads(f.readline())
        if "return" in r or "error" in r: return r
f.readline(); cmd("qmp_capabilities"); cmd("screendump", filename="run/screen.ppm"); time.sleep(1); cmd("quit")
PY
  sleep 2; kill $QPID 2>/dev/null
  # PPM -> PNG with the Python standard library (no sips, ImageMagick or PIL needed).
  [ -f run/screen.ppm ] && python3 - <<'PY' && rm -f run/screen.ppm
import struct, zlib
d = open("run/screen.ppm", "rb").read()
parts, i = [], 0
while len(parts) < 4:
    while d[i:i+1].isspace(): i += 1
    if d[i:i+1] == b"#":
        while d[i:i+1] not in (b"\n", b""): i += 1
        continue
    j = i
    while not d[j:j+1].isspace(): j += 1
    parts.append(d[i:j]); i = j
w, h = int(parts[1]), int(parts[2]); px = d[i+1:i+1+w*h*3]
raw = b"".join(b"\0" + px[y*w*3:(y+1)*w*3] for y in range(h))
def chunk(t, b): return struct.pack(">I", len(b)) + t + b + struct.pack(">I", zlib.crc32(t + b))
open("run/screen.png", "wb").write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
    + chunk(b"IDAT", zlib.compress(raw, 6)) + chunk(b"IEND", b""))
PY
fi
wait $QPID 2>/dev/null
{ echo "host $HOST_OS $HOST_ARCH, accel=$ACCEL, cpu=$CPU"
  echo "ran $(( $(date +%s) - start ))s of ${SECS}s; guest still running at end: $alive (0 = QEMU exited/reset: check qemu.log)"
  echo "ovmf-debug.log: $(wc -l < run/ovmf-debug.log 2>/dev/null || echo 0) lines; serial.log: $(wc -l < run/serial.log 2>/dev/null || echo 0) lines"
  [ -f run/milestones.txt ] && echo "milestones (s after QEMU start): $(tr '\n' ' ' < run/milestones.txt)"
  [ -f run/screen.png ] && echo "screenshot: run/screen.png"; } | tee run/summary.txt

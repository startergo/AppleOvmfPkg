# QEMU setup

## Binary

`tools/run-guest.sh` uses `../qemu-mwait/prefix/bin/qemu-system-x86_64` when it exists, else `qemu-system-x86_64` from
`PATH` (override with `QEMU=`). The patched build is QEMU 10.0.12 from
`../VMqemu3d` with its patches, among them 0020 (TCG TSC scaled to `tsc-frequency`) and 0016
(`QEMU_VCPU_QOS`), plus this repo's `qemu-patches/` 0054 (MONITOR/MWAIT), 0052 (x87) and 0055 (USB keyboard keeps held keys across a
reset). See
[qemu-mwait.md](qemu-mwait.md). The patches fix TCG's emulation; with hardware acceleration a stock QEMU is enough.

`run-guest.sh` exports `QEMU_VCPU_QOS=1`: vCPU threads run at user-interactive QoS, so a busy host stalls them less.

## Accelerator

`run-guest.sh` picks it from the host and the QEMU binary (`qemu-system-x86_64 -accel help`):

| Host | Accelerator |
|---|---|
| Intel Mac with `kern.hv_support` = 1 | `hvf` |
| x86_64 Linux with a usable `/dev/kvm` | `kvm` |
| anything else (Apple silicon, no virtualization) | `tcg` |

`ACCEL=` overrides it. Tested so far: `tcg` on Apple silicon.

## CPU

- `-cpu Penryn,vendor=GenuineIntel,+ssse3,+sse4.1,+sse4.2,+monitor` in every mode, plus `tsc-frequency=1200000000`
  with TCG (stock TCG's ~1 GHz TSC is too slow for 10.6). `CPU=` overrides the whole value.
- Default topology `-smp 2,sockets=1,cores=2,threads=1`. Other topologies (more cores, SMT, 2 packages) also boot;
  pass one with `EXTRA="-smp N,sockets=S,cores=C,threads=T"`.
- The CPUID hypervisor bit is set by default; `APPLE_OVMF_HIDE_HV=1` clears it.

## PCI

The firmware opens no 64-bit PCI MMIO window, so every BAR, 64-bit ones included, is placed below 4 GiB, as on a
Mac Pro 5,1. `-fw_cfg name=opt/ovmf/X-PciMmio64Mb,string=<MB>` opens one (OVMF's own switch).

## Network

`run-guest.sh` uses `e1000-82545em` (8086:100F). 10.6's AppleIntel8254XEthernet matches any Intel device; 10.9's matches
100F but not QEMU's default `e1000` (8086:100E), which leaves 10.9 without a network.

## Recovery HD

Hold Cmd-R while the firmware starts, run `sudo nvram recovery-boot-mode=unused` in macOS before restarting, or pass
`-fw_cfg name=opt/com.apple/boot-recovery,string=yes`, to boot the Recovery HD (10.7 and later) once. The firmware
deletes `recovery-boot-mode` before it boots, so the next start is a normal one. Holding the keys from power-on needs `qemu-patches/0055` and a USB keyboard
(`-device usb-kbd`): stock QEMU's USB keyboard forgets held keys when the firmware resets it. Without the patch,
press Cmd-R after the firmware's keyboard driver has started. The fw_cfg switch works with any QEMU.

## SMC key (OSK)

`tools/osk.sh`: on an Intel Mac the key is read from the host's SMC (`tools/osk-from-smc.c`, built into `out/` on
first use); on Apple silicon it comes from `vm/osk.txt` (64 characters, git-ignored, never commit it).
`APPLE_OVMF_OSK=<file>` overrides both.

## Guest disks

- `vm/fresh-setup.qcow2` (default): a never-booted InstaDMG 10.6.8 image after one Setup Assistant (account `sl`).
- `vm/base-sl1068.qcow2`: an older 10.6.8 install.
- `vm/prepared-sl1068.qcow2`: an overlay with AppleIntelCPUPowerManagement moved aside, for a QEMU without 0054
  (`APPLE_OVMF_BASE_DISK=`).

The base images are read-only; every run boots through a fresh overlay.

## Manual command line

Equivalent of `run-guest.sh` (see the script for the exact line):

```sh
QEMU_VCPU_QOS=1 qemu-system-x86_64 -machine q35,accel=tcg -m 4096 -smp 2,sockets=1,cores=2,threads=1 \
  -cpu Penryn,vendor=GenuineIntel,+ssse3,+sse4.1,+sse4.2,+monitor,tsc-frequency=1200000000 \
  -device isa-applesmc,osk="$(cat vm/osk.txt)" \
  -drive if=pflash,format=raw,unit=0,readonly=on,file=out/OVMF_CODE-DEBUG.fd \
  -drive if=pflash,format=raw,unit=1,file=my-vars.fd \
  -device ich9-ahci,id=sata -drive id=hd0,if=none,format=qcow2,file=my-disk.qcow2 -device ide-hd,bus=sata.0,drive=hd0 \
  -vga std -usb -device usb-kbd -device usb-tablet \
  -debugcon file:ovmf-debug.log -global isa-debugcon.iobase=0x402 -serial file:serial.log
```

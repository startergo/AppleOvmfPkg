# QEMU patches

Three patches in `qemu-patches/`, applied on `dev/vmqemuvga-host` of `../VMqemu3d/src/qemu-10.0.12-utm`. The
default QEMU (`../qemu-mwait/prefix`) is built with all three.

## 0054: TCG MONITOR/MWAIT

AppleIntelCPUPowerManagement idles with `monitor` + `mwait` (ECX bit 0, break on interrupt) and wakes an idle CPU by a
store to the line that CPU monitors.

- MONITOR records the guest-physical cache line and its contents (per vCPU).
- MWAIT accepts ECX bit 0 (other hints raise #GP). It returns at once if no line is armed or the line has changed;
  otherwise the vCPU halts.
- Break events: an interrupt (with ECX bit 0 also one masked by IF = 0; it stays pending until IF = 1) or a store to
  the line. A per-vCPU timer compares the line every 100 µs while the vCPU waits and wakes it when it changed. Any
  wake-up disarms the monitor.
- Reset clears the state; a vmstate subsection migrates the armed line.

## 0052: x87 loads at full precision

FLD/FILD/FBLD convert at full precision; the x87 precision control rounds only arithmetic results (Intel SDM vol. 1,
8.1.5.2). AquaMark needs it under TCG.

## 0055: USB keyboard keeps held keys across a reset

QEMU's HID keyboard forgot the keys held when the host reset it, so a combination held from power-on (Cmd-R for
the Recovery HD) never reached the firmware, which resets the keyboard while it enumerates USB. With the patch,
a reset folds the queued key events into the held keys and keeps them, and the next poll (or the host setting the
protocol) sends one report with them, as a real keyboard does.

## Building

```sh
git clone --shared ../VMqemu3d/src/qemu-10.0.12-utm ../qemu-mwait/src
git -C ../qemu-mwait/src checkout -b mwait dev/vmqemuvga-host
git -C ../qemu-mwait/src apply --index <this-repo>/qemu-patches/0054-qemu-tcg-monitor-mwait.patch   # commit, then 0052 and 0055
# configure like the original build (its build/meson-logs/meson-log.txt), except
#   --prefix=../qemu-mwait/prefix --target-list=x86_64-softmmu
ninja -C ../qemu-mwait/src/build && ninja -C ../qemu-mwait/src/build install
```

Apply with `git apply --index` and commit; `git am` fails on the patch header. Never write to
`../VMqemu3d/src/qemu-10.0.12-utm` itself.

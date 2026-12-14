# Build, run, gate

## Dependencies

Shared, read-only, next to the repo (paths relative to the main checkout):

- `../OpenCorePkg`: OpenCorePkg 1.0.9+, or master from commit 3b273da4 on (Oc* libraries, OpenRuntime, OpenHfsPlus, AppleModels, Apple headers).
- `../OpenCorePkg/UDK`: acidanthera audk (the edk2 fork OpenCorePkg builds against; contains OvmfPkg), set up by
  `../OpenCorePkg/build_oc.tool`, BaseTools built.
- `../qemu-mwait`: the patched QEMU ([qemu.md](qemu.md)).

The project directory must not contain spaces (edk2 restriction).

## Build

`tools/build-ovmf.sh DEBUG|RELEASE [edk2 build args]`

- Toolchain: `XCODE5` (Xcode clang) on macOS, `GCC` on Linux, override with `TOOLCHAIN=`; on a non-x86_64 Linux host (Asahi Linux, for example) the x86_64 cross compiler
  `x86_64-linux-gnu-gcc` is used when installed (`GCC_BIN`); X64,
  `-D SMM_REQUIRE=FALSE -D SECURE_BOOT_ENABLE=FALSE`; parallel jobs = the host's CPU count (override with `MGL_JOBS`).
- Builds `AppleOvmfPkg/AppleOvmfPkgX64.dsc` when present, else stock `OvmfPkg/OvmfPkgX64.dsc`.
- Output: `Build/AppleOvmfX64/<TARGET>_<TOOLCHAIN>/FV/`, copied to `out/OVMF-<TARGET>.fd`, `out/OVMF_CODE-<TARGET>.fd`,
  `out/OVMF_VARS-<TARGET>.fd`.
- About 40 s on an M4 Pro when idle; much slower at background priority or while Spotlight indexes `Build/` (consider
  excluding the folder from Spotlight).
- Env overrides: `APPLE_OVMF_UDK` (edk2 tree), `PYTHON_COMMAND`.
- On macOS the script forces `/usr/bin` first in `PATH` (Homebrew GNU ar/ranlib break Apple ld) and adds
  `-Wno-cast-function-type-mismatch` to `Conf/tools_def.txt` for Xcode 26 clang.

## Run logs (`run/`)

- `ovmf-debug.log`: firmware DEBUG output (port 0x402)
- `serial.log`: COM1, console text and the kernel log (`serial=3`, `debug=0x108`)
- `qemu.log`, `screen.png`, `summary.txt`
- `milestones.txt`: boot timing, seconds from QEMU start until each milestone line first appears (`SECONDS` is the
  run length, not the boot time)

## Gate and milestones

| | Meaning | Evidence |
|---|---|---|
| M1 | firmware reached BDS | `[Bds]` in `run/ovmf-debug.log` |
| M2 | `boot.efi` started | `boot.efi` in `run/ovmf-debug.log` |
| M3 | kernel running | `Darwin Kernel Version` in `run/serial.log` |
| M4 | root mounted | `BSD root:` |
| M5 | SMC/DSMOS ok | `DSMOS has arrived` |
| M6 | userland up | `launchd` and no `panic(` |

- One guest at a time on this machine: before a boot, check that no `qemu-system-x86_64` runs and that `vm/host.lock`
  does not exist.
- Milestones are read within the run's time. At background priority (`taskpolicy -b`) the untouched install can miss
  DSMOS within 900 s; give such runs 1200 s or more.
- Frozen firmware builds: `vm/fw/<name>/`.

## Repo layout

```
AppleOvmfPkg/         this edk2 package: .dec, AppleOvmfPkgX64.dsc/.fdf (derived from OvmfPkg), modules/libs
tools/                build-ovmf.sh, run-guest.sh, gate.sh, identity-from-host.sh, osk.sh (+ osk-from-smc.c); ci/ (docs/ci.md); debug/ holds host-side debugging helpers (tools/debug/README.md)
qemu-patches/         QEMU patches on top of ../VMqemu3d's tree (0054 MONITOR/MWAIT, 0052 x87, 0055 USB keyboard held keys)
docs/                 design, OpenCore integration, QEMU, identity, this file
vm/                   [git-ignored] base-sl1068-fresh.qcow2 + fresh-setup.qcow2 (default, never written), base-sl1068.qcow2 (never written), prepared-sl1068.qcow2, osk.txt, identity.txt,
                      fw/<name>/ (frozen builds), ref/ (xnu-1504.15.3 source, KDK 10K549, ...), host.lock
wt/<task>/            [git-ignored] worktree per task
```

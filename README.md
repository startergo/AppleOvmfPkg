# Apple OvmfPkg

OVMF firmware for QEMU x86_64 that boots Mac OS X **directly**, the way VMware Fusion's EFI does. The Apple pieces
(HFS+, GPT and Apple Partition Map, boot policy, SMBIOS/DataHub identity, console, fat-binary loader) are built into the firmware. No OpenCore or
Clover on any disk, and no `config.plist`.

Runs on QEMU `q35` with CPU `Penryn` and SMC from QEMU's `isa-applesmc`. The scripts detect the host: hardware
acceleration (HVF on an Intel Mac, KVM on x86_64 Linux) when the host and QEMU support it, else TCG (Apple silicon,
other hosts). Nothing in the firmware is specific to one macOS version. Tested so far, with TCG on Apple silicon:
Mac OS X 10.6, OS X 10.9, and the 10.7 to 10.10 Recovery systems.

**Status:**

- 10.6: the installed 10.6.8 boots to the Finder desktop; the 10.6.4 and 10.6.0 install DVDs and the 10.6.3 Server
  install disc boot.
- 10.9: 10.9.5, installed from Apple's Internet Recovery, boots to the desktop. With the emulated Radeon HD 5870 of
  `../VMqemu3d`'s QEMU, Apple's AMDRadeonX3000 driver runs with OpenGL 4.1 core; sleep and wake (ACPI S3) and sound
  (AppleHDA) work there too. Those come from QEMU devices and patches in `../VMqemu3d`; the firmware needs nothing
  for them.
- Recovery: the Recovery HD (Cmd-R, NVRAM or fw_cfg) and Apple's Internet Recovery images of 10.7 to 10.10 boot.
- A Mac Edition HD 5870 option ROM (EFI UGA driver) drives the boot screen.

## Build

```sh
tools/build-ovmf.sh DEBUG        # or RELEASE -> out/OVMF_CODE-<TARGET>.fd, out/OVMF_VARS-<TARGET>.fd
```

Needs `../OpenCorePkg` (with its `UDK` edk2 tree) next to this repo, and Xcode on macOS or GCC on Linux. Details: [docs/build-and-run.md](docs/build-and-run.md).

## Run

```sh
tools/run-guest.sh [SECONDS=900] [CODE_FD] [VARS_FD]
```

Boots the 10.6.8 guest headless from a fresh overlay on `vm/fresh-setup.qcow2` (the base images are never written),
then saves a screenshot and the logs in `run/`.

| Option (env) | Effect |
|---|---|
| `QEMU=` | QEMU binary (default `../qemu-mwait/prefix`, the patched build, else `qemu-system-x86_64` from `PATH`; see [docs/qemu.md](docs/qemu.md)) |
| `ACCEL=tcg\|hvf\|kvm`, `CPU=` | override the detected accelerator / the `-cpu` value |
| `APPLE_OVMF_IDENTITY=host\|<file>` | pass a real Mac's identity (see below) |
| `APPLE_OVMF_HIDE_HV=1` | clear the CPUID hypervisor bit (set by default, as on QEMU and Fusion) |
| `APPLE_OVMF_BASE_DISK=` | another base disk |
| `KEEP_DISK=1`, `KEEP_VARS=1` | reuse the previous run's disk overlay / NVRAM |
| `EXTRA="..."` | extra QEMU arguments |

Only one guest at a time on this machine (`vm/host.lock`).

## Mac identity

Default: model **MacPro5,1** (board-id `Mac-F221BEC8`, Boot ROM `144.0.0.0.0`) with a serial, MLB, ROM and UUID
derived from the VM's UUID. A real Mac's values can be passed in from outside, like Fusion's `reflectHost`:

```sh
tools/identity-from-host.sh --save             # on an Intel Mac: write vm/identity.txt (never commit it)
APPLE_OVMF_IDENTITY=vm/identity.txt tools/run-guest.sh
```

Details: [docs/identity.md](docs/identity.md).

## Gate

```sh
tools/gate.sh 900               # build + boot + report the furthest milestone
tools/gate.sh --no-build 900
```

M1 firmware BDS, M2 `boot.efi`, M3 kernel, M4 root mounted, M5 DSMOS, M6 launchd without panic.

## Documentation

- [docs/design.md](docs/design.md): how the firmware boots macOS, NVRAM and default boot-args, design rules
- [docs/opencore-integration.md](docs/opencore-integration.md): which OpenCorePkg pieces are used or re-implemented
- [docs/qemu.md](docs/qemu.md): QEMU binary, CPU, PCI, SMC key, guest disks, manual command line
- [docs/qemu-mwait.md](docs/qemu-mwait.md): the QEMU patches (MONITOR/MWAIT, x87) and how to build that QEMU
- [docs/identity.md](docs/identity.md): Mac identity and `tools/identity-from-host.sh`
- [docs/ci.md](docs/ci.md): local CI in a Tart macOS VM, the pinned toolchain, the manual GitHub workflow
- [docs/build-and-run.md](docs/build-and-run.md): build details, logs, gate, repo layout

## Credits

- [TianoCore edk2](https://github.com/tianocore/edk2) OvmfPkg (Intel, Red Hat, Hewlett Packard Enterprise, Microsoft
  and contributors): the platform DSC/FDF, the BDS library and the flash layout are derived from it. Built against
  Acidanthera's [audk](https://github.com/acidanthera/audk). OVMF's PCI IRQ routine is itself ported from SeaBIOS.
- [OpenCorePkg](https://github.com/acidanthera/OpenCorePkg) (Acidanthera): OpenPartitionDxe, the `Oc*` libraries and the AppleModels
  data are linked unmodified; `AppleOvmfPkg/OpenHfsPlus` is a copy of its HFS+ driver (BSD; Vladislav Yaroshchuk, Gabriel L.
  Somlo) with extents-overflow support added; the serial/MLB generator follows its `macserial`; the fat-binary loader,
  console, boot policy and fuzzy kernelcache follow OpenCore's design.
- [QEMU](https://www.qemu.org): the QEMU tree and its patches 0016 and 0020 come from `../VMqemu3d`; `qemu-patches/0052`
  is ported from the rsvga project's QEMU tree.
- [macid](https://github.com/startergo/macid) (the identifier part of Hackintool's System report, with macserial):
  used by `tools/identity-from-host.sh --from-macid`.

## Licensing

edk2/audk and OpenCorePkg code is BSD-2-Clause-Patent / BSD-3-Clause. Do not commit Apple binaries to this repo.

**Apple hardware.** The firmware and scripts also run on non-Apple hosts such as x86_64 Linux. macOS itself is
licensed by Apple's software license agreement, which allows it only on Apple-branded computers: from OS X Lion on,
up to two additional virtual instances on a Mac you own or control that already runs macOS; for Mac OS X 10.6, only
the Server edition allows virtualization (one license per copy, on Apple-branded hardware). Run macOS guests on a Mac,
and check the agreement of the version you use. This is not legal advice.

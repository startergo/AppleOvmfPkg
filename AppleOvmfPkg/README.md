# AppleOvmfPkg

The edk2 package: OVMF (`OvmfPkgX64`) plus the Apple pieces that let it boot macOS from the firmware alone (tested with Mac OS X 10.6 and OS X 10.9).

## Layout

| Path | What |
|---|---|
| `AppleOvmfPkgX64.dsc` / `.fdf` | Platform description and flash layout, derived from OVMF's; OVMF's own modules come from the edk2 tree. Build switches `APPLE_IDENTITY` (default `TRUE`) and `FUZZY_KERNELCACHE` (default `FALSE`). No 64-bit PCI MMIO window (`PcdPciMmio64Size` 0). |
| `AppleOvmfPkg.dec` | PCDs `PcdAppleIdentity`, `PcdAppleFuzzyKernelcache`. |
| `Include/Fdf/OvmfPkgDefines.fdf.inc` | OVMF's 4 MB flash layout, unchanged. |
| `Library/PlatformBootManagerLib` | OVMF's BDS plus `AppleBoot.c` (Mac boot option, blessed-system boot, low-memory page reservation), `AppleConsole.c` (console for `boot.efi`) and `AppleUgaGop.c` (GOP over UGA). |
| `ApplePlatformDxe` | Apple SMBIOS, Data Hub, NVRAM defaults, identity, DevicePathPropertyDatabase, AppleGraphicsPolicy. |
| `FatBinaryDxe` | Loads the x86_64 slice of Apple's fat `boot.efi`. |
| `FuzzyKernelcacheDxe` | Off by default: serves the newest `kernelcache_x86_64*` when `boot.efi` asks for a missing `\kernelcache`. |
| `OpenHfsPlus` | HFS+ driver copied from OpenCorePkg (`Staging/OpenHfsPlus`), with one change: files in more than 8 fragments are read through the extents overflow file. |
| `OpenPartitionDxe` | Partition driver from OpenCorePkg (`Platform/OpenPartitionDxe`), unmodified, in place of MdeModulePkg's: adds the Apple Partition Map. |

OpenCorePkg libraries linked into `ApplePlatformDxe`, unmodified: `OcStringLib`, `OcDirectResetLib`, `OcVariableLib`,
`OcFileLib`, `OcDevicePathLib`, `OcMiscLib`, `OcCpuLib`, `OcMemoryLib`, `OcMacInfoLib`, `OcDataHubLib`, `OcSmbiosLib`,
`OcDevicePropertyLib`.

## Boot flow

1. OVMF's BDS runs.
2. A graphics card whose option ROM installs only UGA gets a GOP on top of it (`AppleProvideGopOverUga`); the console
   is set to text + GOP with ConsoleControl (`AppleConsoleSetup`).
3. `AppleRegisterMacBootOption` adds a `Boot####` for the Mac OS X system at the front of `BootOrder`;
   `AppleReserveLowMemoryPage` reserves the last page of the first low memory region when a one-page usable
   descriptor follows it (the 10.6 kernel would hand that page out twice).
4. With Cmd-R held at startup, NVRAM `recovery-boot-mode` set (deleted first), or
   `-fw_cfg name=opt/com.apple/boot-recovery,string=yes`, the Recovery HD's
   `\com.apple.recovery.boot\boot.efi` boots once instead (`AppleBootRecoveryIfRequested`); otherwise the
   blessed system boots: blessed file from the HFS+ volume header, else blessed folder + `\boot.efi`, else
   `\System\Library\CoreServices\boot.efi`. `FatBinaryDxe` loads its x86_64 slice.
5. `boot.efi` reads SMBIOS, Data Hub, NVRAM and device properties from `ApplePlatformDxe` and starts the kernel.

## `ApplePlatformDxe`

| Part | What | Library |
|---|---|---|
| NVRAM | default `boot-args` (see [design.md](../docs/design.md)); identity variables rewritten every boot | `OcVariableLib` |
| Data Hub | platform and model records, `FSBFrequency`, `InitialTSC`, `ARTFrequency` | `OcDataHubLib`, `OcCpuLib` |
| SMBIOS | QEMU's DMI tables patched in place; Apple types 128 and 131, plus 133/134 when the model has them | `OcSmbiosLib`, `OcMacInfoLib` |
| DevicePathPropertyDatabase | device properties `boot.efi` passes to the kernel | `OcDevicePropertyLib` |
| AppleGraphicsPolicy | needed by Mac Edition graphics ROMs; member 5 stores a property as `@<unit>,<name>` in the database above, the other members return `EFI_UNSUPPORTED` | - |

The Data Hub `FSBFrequency` record is boot-critical: the 10.6 kernel panics in `tsc_init` without it. A build with
`-D APPLE_IDENTITY=FALSE` (QEMU's own SMBIOS, no Data Hub) therefore does not boot; it exists for comparison runs.

Identity defaults and overrides: [docs/identity.md](../docs/identity.md).

## Build and test

```
tools/build-ovmf.sh DEBUG                       # out/OVMF_CODE-DEBUG.fd
tools/gate.sh 900                               # build + boot + milestone report
```

Logs: `run/build.log`, `run/ovmf-debug.log` (firmware), `run/serial.log` (console + kernel), `run/qemu.log`,
`run/screen.png`. Milestones: [docs/build-and-run.md](../docs/build-and-run.md).

## Known gaps

- Guest NVRAM changes last only as long as the VARS file (`run-guest.sh` starts from a fresh copy unless `KEEP_VARS=1`);
  identity variables are rewritten every boot.
- Tested with Mac OS X 10.6 and OS X 10.9, and with the 10.7 to 10.10 Recovery systems; other versions are untested.
  Volumes must be HFS+ (no APFS driver).
- Sleep/wake and sound are tested only with QEMU devices outside this repo (`../VMqemu3d`: the Mac Pro 5,1's ICH10
  USB controllers and their ACPI, Intel HD Audio with a Realtek ALC885 codec).
- With the Mac Edition HD 5870 ROM, the 10.6.4 installer's ATI5000Controller stops in PowerPlay setup (an emulated-card
  issue, not the firmware).

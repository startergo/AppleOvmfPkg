# OpenCore integration

The firmware boots Mac OS X without OpenCore on any disk. It links a few OpenCorePkg libraries, re-implements some
OpenCore behaviour in its own code, and leaves the rest out.

## Linked from OpenCorePkg

| Piece | OpenCorePkg source | Used for |
|---|---|---|
| OpenHfsPlus driver | `Staging/OpenHfsPlus`, copied to `AppleOvmfPkg/OpenHfsPlus` | HFS+: read the macOS volume and load `boot.efi`. The copy adds the extents overflow file, so files in more than 8 fragments (such as the 10.7 Recovery kernelcache) can be read; upstream stops after the first 8 extents |
| OpenPartitionDxe driver | `Platform/OpenPartitionDxe` | partitions: MBR, GPT, El Torito, UDF, and the Apple Partition Map of Mac OS X install discs without GPT (replaces MdeModulePkg's PartitionDxe) |
| `OcCpuScanProcessor` | `Library/OcCpuLib` | CPU, TSC, FSB, bus ratio for Data Hub and SMBIOS |
| `GetMacInfo` | `Library/OcMacInfoLib` (AppleModels) | MacPro5,1 model data |
| `OcSmbiosTablePrepare`, `OcSmbiosCreate`, `OcSmbiosGetSmcVersion`, `OcSmbiosTableFree` | `Library/OcSmbiosLib` | Apple SMBIOS (types 128, 131, and 133/134 when the model has them), patched into QEMU's DMI table |
| `OcDataHubInstallProtocol`, `UpdateDataHub` | `Library/OcDataHubLib` | Apple Data Hub records (FSBFrequency, model, ...) |
| `OcSetNvramVariable` | `Library/OcVariableLib` | default `boot-args`, identity variables |
| `OcDevicePathPropertyInstallProtocol` | `Library/OcDevicePropertyLib` | DevicePathPropertyDatabase: device properties `boot.efi` passes to the kernel |
| support libraries | `OcStringLib`, `OcMiscLib`, `OcMemoryLib`, `OcFileLib`, `OcDevicePathLib`, `OcDirectResetLib` | dependencies of the above |

All except the two drivers are linked into `ApplePlatformDxe`. OpenPartitionDxe is built from OpenCorePkg unmodified.

## Re-implemented in AppleOvmfPkg

| Piece | File | OpenCore counterpart |
|---|---|---|
| Fat-binary loader: x86_64 slice of Apple's fat `boot.efi` | `FatBinaryDxe` | `OcBootManagementLib` image loader + `OcMachoLib` |
| Accept `boot.efi`'s writable+executable sections | DSC image-loader PCDs | OpenCore's own image loader |
| ConsoleControl + GOP on the console handle | `PlatformBootManagerLib/AppleConsole.c` | `OcConsoleLib` |
| GOP over UGA, for graphics ROMs that install only UGA; refuses a framebuffer outside the card's BARs or above 4 GiB | `PlatformBootManagerLib/AppleUgaGop.c` | none (`OcConsoleLib` only does UGA over GOP) |
| AppleGraphicsPolicy: member 5 stores a property as `@<unit>,<name>` in the DevicePathPropertyDatabase | `ApplePlatformDxe` | none (OpenCorePkg has the header only) |
| Apple boot policy: blessed file/folder, fallback `\System\Library\CoreServices\boot.efi` | `PlatformBootManagerLib/AppleBoot.c` | `OcAppleBootPolicyLib` |
| Fuzzy kernelcache match (off by default, `-D FUZZY_KERNELCACHE=TRUE`) | `FuzzyKernelcacheDxe` | `Kernel.Scheme.FuzzyMatch` |

## Handled without OpenCore

| Need | How |
|---|---|
| Kernel load at 8 MB | MEMFD moved to 128 MB in this package's flash layout |
| 10.6 kernel's low-memory descriptor merge | `AppleReserveLowMemoryPage` in `AppleBoot.c` |
| Spinlock/TLB-shootdown timeout under TCG | default `boot-args` `slto_us`, computed from the TSC |
| Kernel log on serial | default `boot-args` `debug=0x108 serial=3` |
| Graphics BARs below 4 GiB | no 64-bit PCI MMIO window (`PcdPciMmio64Size` 0) |
| AppleIntelCPUPowerManagement | QEMU-side: `-cpu Penryn,...,+monitor`, `qemu-patches/0054` (MONITOR/MWAIT), `tsc-frequency=1200000000` |
| SMC and OSK | QEMU `isa-applesmc` |

## Not used

- Booter quirks (`OcAfterBootCompatLib`) and `OpenRuntime`: the firmware's own memory layout is enough.
- Kernel patching, kext injection, kernel quirks (`OcAppleKernelLib`): the firmware does not patch the kernel or kexts.
- ACPI patching: QEMU's ACPI tables are used unchanged.
- OpenCore picker, `config.plist`, `ocvalidate`.
- APFS (`OcApfsLib`): not included; the firmware reads HFS+ only.

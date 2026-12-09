# Design: how the firmware boots macOS

| Stage | What the firmware provides | Source |
|---|---|---|
| Find the OS | Partition maps: GPT, MBR, El Torito and the Apple Partition Map; HFS+ driver; Apple boot policy: blessed file/folder from the HFS+ volume header, fallback `\System\Library\CoreServices\boot.efi`; Recovery HD on Cmd-R, NVRAM `recovery-boot-mode` or `opt/com.apple/boot-recovery` | `OpenCorePkg/Platform/OpenPartitionDxe`, `OpenCorePkg/Staging/OpenHfsPlus`; `PlatformBootManagerLib/AppleBoot.c` |
| Load `boot.efi` | Apple's fat (i386 + x86_64) EFI image, with its writable+executable sections | `FatBinaryDxe`; image-loader PCDs |
| Mac identity | Apple SMBIOS + Data Hub + Apple NVRAM identity variables; default MacPro5,1, overridable from QEMU, see [identity.md](identity.md) | `ApplePlatformDxe` with `OcSmbiosLib`, `OcDataHubLib`, `OcMacInfoLib` |
| Console | ConsoleControl + GOP for `boot.efi`; a GOP on top of a UGA-only graphics ROM; a UGA framebuffer outside the card's BARs or above 4 GiB is refused | `PlatformBootManagerLib/AppleConsole.c`, `AppleUgaGop.c` |
| Graphics ROM services | AppleGraphicsPolicy and the DevicePathPropertyDatabase, so a Mac Edition ROM publishes its `ATY,*` properties for the kernel | `ApplePlatformDxe` with `OcDevicePropertyLib` |
| Memory | MEMFD at 128 MB so the kernel loads at 8 MB; the last page of the first low region reserved when a one-page usable descriptor follows it | FDF layout; `AppleBoot.c` |
| Built-in USB | `AAPL,clock-id` on every PCI USB host controller, as on a Mac, so macOS keeps the controllers across sleep instead of unplugging them | `PlatformBootManagerLib/AppleBoot.c` (`AppleUsbProperties`), DevicePathPropertyDatabase |
| PCI | No 64-bit MMIO window: every BAR below 4 GiB, as on a Mac Pro 5,1 | DSC (`PcdPciMmio64Size` 0) |
| NVRAM | default `boot-args`; identity variables | `ApplePlatformDxe` |
| SMC / DSMOS | not the firmware's job: QEMU `-device isa-applesmc,osk=...` | QEMU |

Which OpenCorePkg pieces are linked or re-implemented: [opencore-integration.md](opencore-integration.md).

## Rules

- **No OpenCore config at runtime.** If an OpenCore-style plist is ever embedded to drive OpenCorePkg libraries, it
  must pass `ocvalidate` of the checked-out OpenCorePkg.
- **No kernel or kext patching in the firmware.** A guest problem is fixed in the emulated hardware (QEMU) where
  possible.
- **Minimal.** Only what the boot is shown to need goes into the firmware.

## NVRAM

NVRAM is the second pflash chip (`OVMF_VARS-*.fd`). Use your own copy of the VARS file per VM; the one in `out/` is
the build's template. `tools/run-guest.sh` starts every run from a fresh copy (`run/vars.fd`) unless `KEEP_VARS=1`.

Default `boot-args`, written when the guest has none: `-v keepsyms=1 debug=0x108 serial=3 slto_us=<n> arch=x86_64`.

- `-v`, `keepsyms=1`: verbose boot, kernel symbols kept.
- `debug=0x108`, `serial=3`: kernel log to COM1 (`run/serial.log`), which the gate reads.
- `slto_us=<n>`: raises the kernel's spinlock/TLB-shootdown timeout from 250 ms to the largest value the 10.6 kernel
  holds without overflow (2080000, about 2.1 s, at a 1.2 GHz TSC; computed from the TSC by `AppleSltoInit`). It covers
  vCPU stalls on a busy host. Guest boot-args without `slto_us=` get it appended; a value the kernel would overflow is
  replaced.
- `arch=x86_64`: start the 64-bit kernel for every model.

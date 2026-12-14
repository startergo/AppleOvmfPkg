# Debugging tools

Host-side helpers used while bringing up the firmware and the 10.6 guest. None of them is needed to build or run.

| Tool | What it does |
|---|---|
| `ebcdis.py` | Disassembles EFI Byte Code (EBC), e.g. a graphics card's EFI driver unpacked from its option ROM with `TianoCompress -d --uefi`. Usage: `ebcdis.py FILE.efi` |
| `hfsdump.py` | Read-only HFS+ reader for a raw GPT disk image: list folders, extract files, no mounting. |
| `hfsread.py` | Read-only HFS+ reader that also follows the extents-overflow B-tree, for large or fragmented files (kexts, kernel). |
| `macho-str.py` | Reads C strings at a vmaddr of a thin x86_64 Mach-O kernel, or looks up a symbol's vmaddr. |
| `machobind.py` | Lists the bind and weak-bind entries of a 64-bit Mach-O (which symbols a kext imports, at which address). |
| `ar-align8.py` | Checks and fixes 8-byte alignment of Mach-O members in a static archive, which Xcode 26's linker requires. |
| `qmp-probe.py` | Attaches to a running guest's QMP socket and dumps every vCPU's registers, the code at RIP and the stack. |
| `qmp-pages.py` | Reads a running guest's physical or virtual memory (walking a vCPU's page tables) and decodes a few 10.6 kernel variables (serial mode, boot-args). |
| `qmp-read.py` | Prints text at a guest virtual address, or vCPUs 0 and 1's registers, code at RIP and stack, through monitor commands. |
| `qmp-smp.py` | Samples every vCPU of a running guest (registers, local APIC) through QMP, with an optional screenshot. |
| `qmp-shot.py` | Takes a screenshot of a running guest through QMP and sends optional monitor commands. |
| `screen-profile.py` | Describes a guest screenshot by its colours (desktop, black screen, panic text) without OCR. macOS only (uses `sips`). |

The QMP tools expect a guest started by `tools/run-guest.sh` (socket `run/qmp.sock`).

The firmware-side EBC tracer that logged the HD 5870 Mac ROM driver's execution (a traced copy of `EbcDxe` and PCI,
device-property and UGA wrappers) is kept on the branch `diag/ebc-trace`, not in master.

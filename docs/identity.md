# Mac identity

## Default

Model **MacPro5,1** with its profile from OpenCorePkg's `OcMacInfoLib`: board-id `Mac-F221BEC8`, SMC data, firmware
features, Boot ROM `144.0.0.0.0`, manufacturer "Apple Inc.". Serial and MLB are generated in Apple's MacPro5,1 format
(the way macserial does it), seeded from the system UUID (QEMU `-uuid`, else a fixed placeholder); ROM is taken from
the UUID. They are stable per VM and are not a real machine's. Another model gets a `QM` + 10-character serial and a
17-character MLB. `-fw_cfg name=opt/com.apple/model,string=QEMU1,,1` selects a virtual (non-Apple) profile.

Hardware data (Data Hub FSB/TSC/CPU, SMBIOS types 128/131) is always written: the kernel needs it.

## Overrides

Each field is independent; precedence `-fw_cfg` > `-smbios` > default. The firmware logs the source of every field in
`run/ovmf-debug.log`.

- `-fw_cfg name=opt/com.apple/<key>,string=<value>` with key `model`, `serial`, `MLB`, `ROM` (12 hex digits or
  `xx:xx:...`), `board-id`, `system-id`, `bios-version`. A comma in a value is written `,,`.
- `-smbios type=0,version=` / `type=1,serial=,product=,uuid=` / `type=2,product=` (board-id)`,serial=` (MLB).

The values go to SMBIOS, the Data Hub and the NVRAM variables `4D1EDE05-38C7-4A6A-9CC6-4BCCA8B38C14:` `ROM`, `MLB`,
`SSN`, `HW_ROM`, `HW_MLB`, `HW_SSN`, `HW_BID`, `system-id`, rewritten every boot.

## A real Mac's values: `tools/identity-from-host.sh`

Like Fusion's `smbios.reflectHost`, done by a script outside the firmware. It reads an Intel Mac with read-only
commands (no root) and prints the `-fw_cfg` options:

- `model`: `sysctl hw.model`; `serial`: `IOPlatformSerialNumber` from `ioreg`
- `board-id` and `system-id` (raw 16 bytes) from the device tree
- `MLB`, `ROM`: the NVRAM variables; when absent, the SMBIOS type 2 serial and the en0 MAC address
- `bios-version`: the SMBIOS type 0 version

```sh
tools/identity-from-host.sh                    # show the Intel host's values
tools/identity-from-host.sh --save             # write them to vm/identity.txt (mode 600, git-ignored)
APPLE_OVMF_IDENTITY=host tools/run-guest.sh    # Intel host: read live; elsewhere: use vm/identity.txt
APPLE_OVMF_IDENTITY=path/to/file tools/run-guest.sh
```

On Apple silicon there is no Intel identity: run `--save` on the Intel Mac and copy the file to `vm/identity.txt`.
Take all values from the same Mac, and never commit the file.

## From `macid`: `--from-macid`

`macid` is a command-line tool that reads a Mac's identifiers and generates serials with macserial. Get it from
[macid 1.0.0](https://github.com/startergo/macid/releases/tag/v1.0.0) (`macid-1.0.0-macos.zip`, universal i386 + x86_64,
Mac OS X 10.6 and later, Rosetta 2 on Apple silicon). The binary is unsigned: on a newer macOS remove the quarantine flag
with `xattr -d com.apple.quarantine macid` before running it.

```sh
tools/identity-from-host.sh --from-macid /path/to/macid            # a new generated MacPro5,1 identity
tools/identity-from-host.sh --from-macid /path/to/macid iMac11,3   # another model: also add board-id=... to the file
tools/identity-from-host.sh --from-macid macid.txt                 # output of `macid` run on a real Intel Mac
tools/identity-from-host.sh --from-macid /path/to/macid host       # on the Intel Mac itself
```

It takes Model Identifier, Board ID, FW Version, Serial Number, Board Serial Number (MLB), ROM and System ID, and
refuses output whose Board ID is not `Mac-...`. It never overwrites an existing `vm/identity.txt` unless `FORCE=1`.

## Hardware UUID

`system-id` is passed as the raw device-tree bytes. macOS derives the Hardware UUID from it as a UUID v5 (SHA-1 over
namespace `2A061990-D38D-4440-A139-C497703765AC` + system-id), so the guest shows the same Hardware UUID as the host.

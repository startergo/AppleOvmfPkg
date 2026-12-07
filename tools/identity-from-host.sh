#!/bin/bash
# Real Mac identity for the guest, read OUTSIDE the firmware (VMware Fusion's smbios.reflectHost, done by a script).
# The firmware always boots with its own virtual identity; it uses these values only when QEMU passes them with
#   -fw_cfg name=opt/com.apple/<key>,string=<value>     key: model serial MLB ROM board-id system-id bios-version
#
#   tools/identity-from-host.sh                 print the host's values as key=value (Intel Mac only)
#   tools/identity-from-host.sh --save [FILE]   write them to FILE (default vm/identity.txt, mode 600, git-ignored)
#   tools/identity-from-host.sh --qemu [SRC]    print the QEMU arguments, one per line. SRC: "host" (default) reads
#                                               the Intel host, else falls back to vm/identity.txt; any other SRC
#                                               is a key=value file (e.g. one saved on the Intel Mac, copied here)
#   tools/identity-from-host.sh --from-macid PATH [MODEL|host]
#                                               write vm/identity.txt (mode 600) from macid, the macserial-based
#                                               identity tool (github.com/startergo/macid, release v1.0.0). PATH is either
#                                               - the macid binary: MODEL (default MacPro5,1) runs `macid generate
#                                                 MODEL` (new identity: model, serial, MLB, system-id; any Mac,
#                                                 Rosetta on Apple silicon); "host" runs `macid` on this Intel Mac;
#                                               - a text file with the output of `macid` (no arguments) saved on
#                                                 an Intel Mac: that Mac's own identity (model, board-id, Boot ROM,
#                                                 serial, MLB, ROM, system-id), so it can be copied to this host.
#                                               Refuses to overwrite an existing file unless FORCE=1.
# Read-only on the host. Never commit the output: it identifies a real machine.
set -euo pipefail
SRC_DIR="$(cd "$(dirname "$0")/.." && pwd -P)"
DEFAULT_FILE="$SRC_DIR/vm/identity.txt"
APPLE_GUID=4D1EDE05-38C7-4A6A-9CC6-4BCCA8B38C14
KEYS="model serial MLB ROM board-id system-id bios-version"

die() { echo "identity-from-host: $*" >&2; exit 2; }

is_intel_mac() {
  [ "$(uname -s)" = Darwin ] || return 1
  [ "$(sysctl -n hw.optional.arm64 2>/dev/null || echo 0)" = 1 ] && return 1   # Apple silicon, also under Rosetta
  [ "$(uname -m)" = x86_64 ]
}

# nvram prints non-printable bytes as %xx: decode to raw bytes
nvram_raw() { { nvram "$APPLE_GUID:$1" 2>/dev/null || true; } | sed -n '1s/^[^	]*	//p' | perl -pe 'chomp; s/%([0-9a-fA-F]{2})/chr(hex($1))/ge'; }
# One string field of the first SMBIOS record of a type, from the table AppleSMBIOS publishes.
# smbios_string TYPE OFFSET: OFFSET is the byte holding the string number (type 0 version: 5; type 2 serial: 7).
smbios_string() {
  ioreg -lw0 | sed -n 's/.*"SMBIOS" = <\([0-9a-fA-F]*\)>.*/\1/p' | head -1 | SMB_T="$1" SMB_O="$2" perl -ne 'chomp; $b=pack("H*",$_); $o=0;
    ($want,$off)=($ENV{SMB_T},$ENV{SMB_O});
    while ($o+4 <= length($b)) { ($t,$l)=unpack("CC",substr($b,$o,2)); last if $l<4; $e=index($b,"\0\0",$o+$l); last if $e<0;
      @st=split(/\0/, substr($b,$o+$l,$e-$o-$l)); if ($t==$want) { $i=unpack("C",substr($b,$o+$off,1)); $v=$st[$i-1]; $v=~s/\s+$//; print $v if $i; last }
      last if $t==127; $o=$e+2 }'
}
ioreg_str() { ioreg -c IOPlatformExpertDevice -d 2 | awk -F'"' -v k="$1" '$2==k {print $4; exit}'; }

read_host() {
  is_intel_mac || die "not an Intel Mac: the host has no Mac identity to read (use a file saved on one)"
  local model serial uuid board mlb rom bios
  model="$(sysctl -n hw.model)"
  serial="$(ioreg_str IOPlatformSerialNumber)"
  uuid="$(ioreg_str IOPlatformUUID)"
  # system-id: the raw 16 bytes in the device tree (= SMBIOS type 1 UUID), passed in byte order. macOS 10.6+ does NOT
  # show it as the Hardware UUID: IOPlatformExpert derives that as a name-based UUID v5 (SHA-1 of namespace
  # 2A061990-D38D-4440-A139-C497703765AC + system-id). Passing the raw system-id makes the guest derive the same
  # Hardware UUID as the host. Older systems without the device-tree value fall back to the Hardware UUID string.
  sid="$(ioreg -p IODeviceTree -n platform -r | sed -n 's/.*"system-id" = <\([0-9a-fA-F]\{32\}\)>.*/\1/p' | head -1 | tr a-f A-F)"
  if [ -n "$sid" ]; then
    uuid="${sid:0:8}-${sid:8:4}-${sid:12:4}-${sid:16:4}-${sid:20:12}"
  else
    echo "identity-from-host: no device-tree system-id; using the Hardware UUID string" >&2
  fi
  board="$(ioreg -p IODeviceTree -r -n / -d 1 | sed -n 's/.*"board-id" = <"\([^"]*\)">.*/\1/p' | head -1)"
  mlb="$(nvram_raw MLB | tr -d '\000')"
  [ -n "$mlb" ] || mlb="$(smbios_string 2 7 || true)"   # SMBIOS type 2 (baseboard) serial = the MLB
  rom="$(nvram_raw ROM | perl -0777 -ne 'print unpack("H*", $_)')"
  if [ ${#rom} != 12 ]; then   # no readable ROM variable: use the built-in Ethernet (en0) MAC, the usual Mac convention
    rom="$(ifconfig en0 2>/dev/null | awk '/ether/{print $2; exit}' | tr -d ':' | tr A-F a-f)"
    [ ${#rom} = 12 ] && echo "identity-from-host: no ROM variable; using the en0 MAC address as ROM" >&2
  fi
  echo "model=$model"
  echo "serial=$serial"
  [ -n "$mlb" ]   && echo "MLB=$mlb"   || echo "identity-from-host: no MLB in NVRAM or SMBIOS on this Mac (skipped)" >&2
  [ ${#rom} = 12 ] && echo "ROM=$rom"  || echo "identity-from-host: no ROM variable and no en0 MAC on this Mac (skipped: the firmware then derives one)" >&2
  [ -n "$board" ] && echo "board-id=$board"
  echo "system-id=$uuid"
  # Boot ROM version = SMBIOS type 0 BIOS version (e.g. 144.0.0.0.0; system_profiler shortens it to 144.0.0)
  bios="$(smbios_string 0 5 || true)"
  [ -n "$bios" ] || bios="$(system_profiler SPHardwareDataType 2>/dev/null | awk -F': ' '/Boot ROM Version/{print $2; exit}')"
  [ -n "$bios" ] && echo "bios-version=$bios"
}

read_file() {
  [ -r "$1" ] || die "no identity file $1 (create it with --save on an Intel Mac)"
  grep -E '^(model|serial|MLB|ROM|board-id|system-id|bios-version)=' "$1" || die "$1 has no key=value lines"
}

qemu_args() {
  local line key val
  while IFS= read -r line; do
    key="${line%%=*}"; val="${line#*=}"
    [ -n "$val" ] || continue
    case "$val" in *[![:print:]]*) die "$key has non-printable characters";; esac
    echo "-fw_cfg"
    echo "name=opt/com.apple/$key,string=${val//,/,,}"   # QEMU option syntax: a literal comma is ",,"
  done
}

case "${1:-}" in
  "") read_host ;;
  --save)
    out="${2:-$DEFAULT_FILE}"; data="$(read_host)"
    umask 077; printf '# Mac identity read %s from this Mac. Do not commit.\n%s\n' "$(date '+%Y-%m-%d')" "$data" > "$out"
    echo "saved $(grep -c = "$out") values to $out" ;;
  --qemu)
    src="${2:-host}"
    if [ "$src" = host ]; then
      if is_intel_mac; then read_host | qemu_args; else read_file "$DEFAULT_FILE" | qemu_args; fi
    else
      read_file "$src" | qemu_args
    fi ;;
  --from-macid)
    src="${2:-}"; model="${3:-MacPro5,1}"; out="$DEFAULT_FILE"
    [ -n "$src" ] || die "usage: --from-macid PATH [MODEL|host]"
    [ -e "$src" ] || die "$src does not exist"
    if [ -e "$out" ] && [ "${FORCE:-0}" != 1 ]; then
      die "$out exists (it may hold a real Mac's identity); move it away or run with FORCE=1"
    fi
    # macid prints "  <Label><spaces><value>" lines; take the first value of a label
    field() { printf '%s\n' "$text" | sed -n "s/^ *$1   *//p" | head -1 | sed 's/[[:space:]]*$//'; }
    if [ -x "$src" ] && [ ! -d "$src" ] && [ "$model" != host ]; then
      text="$("$src" generate "$model" 2>&1)" || die "macid generate $model failed: $text"
      how="generated $(date '+%Y-%m-%d') by macid generate $model (not a real Mac)"
      g_model="$(field 'Model Identifier')"; [ -n "$g_model" ] || g_model="$model"
      lines="model=$g_model
serial=$(field 'Serial Number')
MLB=$(field 'Board Serial Number')
system-id=$(field 'SmUUID')"
    else
      if [ -x "$src" ] && [ ! -d "$src" ]; then
        is_intel_mac || die "macid on this Mac reads its own identity, and only an Intel Mac has one to use"
        text="$("$src" 2>&1)" || die "macid failed: $text"
        how="read $(date '+%Y-%m-%d') from this Mac by macid"
      else
        text="$(cat "$src")"
        how="copied $(date '+%Y-%m-%d') from macid output in $src"
      fi
      g_model="$(field 'Model Identifier')"
      case "$(field 'Board ID')" in Mac-*) ;; *) die "no Intel Mac identity in the macid output (Board ID is not Mac-...; Apple silicon has none)";; esac
      rom="$(field 'ROM' | tr -d ':' | tr A-F a-f)"; [ ${#rom} = 12 ] || rom=""
      lines="model=$g_model
serial=$(field 'Serial Number')
MLB=$(field 'Board Serial Number')
ROM=$rom
board-id=$(field 'Board ID')
system-id=$(field 'System ID')
bios-version=$(field 'FW Version')"
    fi
    lines="$(printf '%s\n' "$lines" | grep -v '=$')"
    for k in model serial system-id; do
      printf '%s\n' "$lines" | grep -q "^$k=" || die "no $k in the macid output"
    done
    umask 077
    { printf '# Mac identity %s. Do not commit.\n' "$how"; printf '%s\n' "$lines"; } > "$out"
    echo "wrote $(grep -c = "$out") values to $out"
    case "$lines" in *board-id=*) ;; *)
      [ "$g_model" = "MacPro5,1" ] || echo "note: the firmware's default board-id is MacPro5,1's (Mac-F221BEC8); add board-id=<this model's> to $out" >&2 ;;
    esac
    echo "boot with: APPLE_OVMF_IDENTITY=$out tools/run-guest.sh" ;;
  -h|--help) sed -n '2,21p' "$0" ;;
  *) die "unknown option $1 (see --help)" ;;
esac

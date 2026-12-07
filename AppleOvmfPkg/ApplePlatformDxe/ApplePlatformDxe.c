/** @file
  Apple platform DXE driver (AppleOvmfPkg).

  Installs the Apple firmware environment Mac OS X's boot.efi expects:
   1. Apple NVRAM defaults (boot-args etc.) when absent.
   2. Apple Data Hub entries (OcDataHubLib): FSB frequency and the other
      CPU data 10.6 needs to initialise its timebase, plus the identity.
   3. Apple-flavoured SMBIOS (OcSmbiosLib, "Create" mode): QEMU's own
      tables patched with the identity plus the Apple-specific types
      128 (firmware information) and 131 (processor type); see
      AppleDumpSmbiosTypes() for what is really installed.

  Identity: like VMware Fusion, which gives every macOS guest its own
  identity by default and only mirrors the host when asked, the default
  identity here is a VIRTUAL Mac (AppleIdentity.h: model "QEMU1,1",
  board-id "QEMU Q35 Virtual Platform", vendor "QEMU", serial/MLB/ROM
  derived from the system UUID).  Nothing about a real Mac is shipped,
  and no Mac model database is involved unless a model is overridden.

  Overrides, each one independent (Fusion .vmx style, but through QEMU's
  own command line):
    - QEMU -smbios type=0 (version=), type=1 (serial=, product=,
      uuid=) and type=2 (product= is the board-id, serial= is the
      MLB): used instead of the defaults.
    - QEMU fw_cfg -fw_cfg name=opt/com.apple/<key>,string=<value> with
      key in serial, MLB, system-id, board-id, model, ROM, bios-version.
  Precedence: fw_cfg > -smbios > default.  A model override (i.e. a
  real Mac model name such as "MacPro5,1") selects that model's platform
  data from OpenCorePkg's OcMacInfoLib (AppleModels); the virtual
  default does not.  The effective values are also published to the
  Apple NVRAM variables the OS reads (ROM, MLB, SSN, HW_ROM, HW_MLB,
  HW_SSN, HW_BID, system-id).

  With PcdAppleIdentity FALSE (-D APPLE_IDENTITY=FALSE) only the
  boot-args default is written and QEMU's own SMBIOS stays in place.

  Boot-args (default, written to NVRAM only when absent):
    -v keepsyms=1 debug=0x108 serial=3 slto_us=<n> arch=x86_64   (n = 2080000 at a 1.2 GHz TSC)
  When the guest has boot-args of its own without an slto_us= token, " slto_us=<n>" is
  appended and the rest is kept, so the TLB-shootdown margin survives edited boot-args; a guest
  that sets slto_us itself keeps its value (slto_us=250000 is the kernel's own default) unless
  the 10.6 kernel would overflow it (AppleSltoInit), which replaces it.
  0x108 = DB_LOG_PI_SCRN (0x100) | DB_KPRT (0x8).  DB_KPRT is what makes the 10.6 kernel
  program the UART and enable serial output: xnu-1228 pe_kprintf.c only calls serial_init()
  (the sole code that sets uart_initted) when (debug & DB_KPRT); without it every byte written
  to COM1 is dropped by uart_putc().  A/B on the pristine 10.6.8 disk (QMP read of the live
  kernel at boot): debug=0x100 -> disable_serial_output=1 and serial.log ends after
  boot.efi's "Loading drivers..." (the desktop still boots, silently); debug=0x108 ->
  disable_serial_output=0 and the kernel log reaches COM1 (run/serial.log).
  arch=x86_64: 10.6 boot.efi starts the 32-bit kernel for a model it does not know as 64-bit capable; the virtual
  default QEMU1,1 booted RELEASE_I386 in 7 of 7 gates (MacPro5,1: RELEASE_X86_64). arch= in boot-args overrides it.
  slto_us (microseconds) raises the kernel's LockTimeOut from its 250 ms default to the largest
  value the kernel holds without overflow, about 2.1 s (AppleSltoInit; 2026-12-06: 4 s overflowed,
  1 s before that): with QEMU_VCPU_QOS=1 in the foreground the longest vCPU stall
  measured was 68 ms even with every host core busy, but QEMU at background priority
  (taskpolicy -b) stalled a vCPU for 2.9 s, which 1 s would not survive.  Evidence (10.6.8 mach_kernel, xnu-1504.15.3, disassembled): ml_init_lock_timeout()
  parses "slto_us" and stores v*1000 ns into LockTimeOut; pmap_flush_tlbs() (pmap.c:2741)
  waits LockTimeOut for every CPU's cpu_tlb_invalid to clear, then NMIPIs and waits one more
  LockTimeOut and panics "TLB invalidation IPI timeout" regardless.  Under QEMU TCG the
  second vCPU can be stalled longer than 250 ms by the host, which panicked the boot at
  uptime 197 s (kextd unloading a kext).  The NVRAM default is the firmware-owned knob; a
  guest may still override it with its own boot-args.

  Copyright (c) 2024, AppleOvmfPkg contributors
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Library/UefiLib.h>
#include <Library/PrintLib.h>
#include <Library/DebugLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/BaseLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>
#include <Library/QemuFwCfgLib.h>
#include <Library/OcMacInfoLib.h>
#include <Library/OcCpuLib.h>
#include <Library/OcDataHubLib.h>
#include <Library/OcSmbiosLib.h>
#include <Library/OcVariableLib.h>
#include <Library/OcDevicePropertyLib.h>
#include <Protocol/DevicePathPropertyDatabase.h>
#include <Protocol/DataHub.h>
#include <Protocol/Smbios.h>
#include <IndustryStandard/SmBios.h>

#include "AppleIdentity.h"

//
// Where each effective identity value came from (for the DEBUG line):
// Default = the virtual identity, Derived = computed from the system
// UUID, Smbios / FwCfg = given on the QEMU command line.
//
typedef enum {
  IdSourceDefault = 0,
  IdSourceDerived,
  IdSourceSmbios,
  IdSourceFwCfg
} APPLE_ID_SOURCE;

typedef struct {
  CHAR8            Serial[OC_OEM_SERIAL_MAX];
  CHAR8            Mlb[OC_OEM_SERIAL_MAX];
  CHAR8            BoardId[64];
  CHAR8            Model[32];
  CHAR8            BiosVersion[32];
  UINT8            Rom[6];
  EFI_GUID         Uuid;
  APPLE_ID_SOURCE  SerialSource;
  APPLE_ID_SOURCE  MlbSource;
  APPLE_ID_SOURCE  BoardIdSource;
  APPLE_ID_SOURCE  ModelSource;
  APPLE_ID_SOURCE  BiosVersionSource;
  APPLE_ID_SOURCE  RomSource;
  APPLE_ID_SOURCE  UuidSource;
} APPLE_IDENTITY;

//
// Only filled when a model override selects a real Mac model
// (OcMacInfoLib); the virtual default never uses it.
//
STATIC MAC_INFO_DATA  mMacInfo;
STATIC OC_CPU_INFO    mCpuInfo;
STATIC APPLE_IDENTITY mIdentity;

//
// Apple boot-args default, written to NVRAM only when the guest has
// none of its own (see the file header for why each one is there).
//
STATIC CHAR8  mBootArgs[80];   // AppleSltoInit: "-v keepsyms=1 debug=0x108 serial=3 slto_us=<n> arch=x86_64"

//
// System UUID used when QEMU was not given -uuid.  Kept as an object
// because an initialiser list cannot be taken with &.
//
STATIC CONST EFI_GUID  mApplePlaceholderUuid = APPLE_IDENTITY_PLACEHOLDER_UUID;

//
// The default serial number and MLB are base-36 (0-9A-Z) renderings of
// the system UUID, read as a 128-bit big-endian number in RAW (text)
// order, so the digits depend on what the user typed with -uuid and not
// on a byte order.  Two guests with different UUIDs never share them.
//
#define APPLE_IDENTITY_BASE 36

STATIC
VOID
AppleDivide36 (
  IN OUT UINT8  *Number,
  OUT    UINT8  *Remainder
  )
{
  UINTN   Index;
  UINT32  Carry;
  UINT32  Value;

  Carry = 0;
  for (Index = 0; Index < 16; Index++) {
    Value         = (Carry << 8) | Number[Index];
    Number[Index] = (UINT8)(Value / APPLE_IDENTITY_BASE);
    Carry         = Value % APPLE_IDENTITY_BASE;
  }

  *Remainder = (UINT8)Carry;
}

STATIC
CHAR8
AppleBase36Digit (
  IN UINT8  Value
  )
{
  STATIC CONST CHAR8  Alphabet[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ";

  return Alphabet[Value];
}

//
// MacPro5,1 serial and MLB in Apple's legacy format, generated the way
// OpenCorePkg's macserial does it (Utilities/macserial/macserial.c,
// get_serial / get_mlb / verify_mlb_checksum; data from
// modelinfo_autogen.h: serial pattern "CK151076EUH", model code "EUH",
// board code "BH8", production years 2010-2013), with a pseudo-random
// generator seeded from the system UUID instead of arc4random, so the
// values are stable per VM.  The result decodes and verifies as
// "Possibly" valid with macserial / macid; it is not a real machine's.
//
#define APPLE_MP51_COUNTRY     "CK"
#define APPLE_MP51_MODEL_CODE  "EUH"
#define APPLE_MP51_BOARD_CODE  "BH8"
#define APPLE_SERIAL_LINE_MAX       3399
#define APPLE_SERIAL_LINE_REPR_MAX  1155

STATIC CONST CHAR8  mAppleBase34[] = "0123456789ABCDEFGHJKLMNPQRSTUVWXYZ";

STATIC
UINT32
AppleIdRandom (
  IN OUT UINT64  *State
  )
{
  UINT64  X;

  //
  // xorshift64*: deterministic, good enough to pick serial fields.
  //
  X      = *State;
  X     ^= X >> 12;
  X     ^= X << 25;
  X     ^= X >> 27;
  *State = X;
  return (UINT32)(MultU64x64 (X, 0x2545F4914F6CDD1DULL) >> 32);
}

STATIC
BOOLEAN
AppleMlbChecksumOk (
  IN CONST CHAR8  *Mlb,
  IN UINTN        Length
  )
{
  UINTN  Checksum;
  UINTN  Index;
  UINTN  Value;

  Checksum = 0;
  for (Index = 0; Index < Length; Index++) {
    for (Value = 0; Value < sizeof (mAppleBase34) - 1; Value++) {
      if (Mlb[Index] == mAppleBase34[Value]) {
        break;
      }
    }

    if (Value == sizeof (mAppleBase34) - 1) {
      return FALSE;
    }

    Checksum += ((((Index & 1) == (Length & 1)) ? 2 : 0) + 1) * Value;
  }

  return (Checksum % (sizeof (mAppleBase34) - 1)) == 0;
}

STATIC
VOID
AppleDeriveMacPro51 (
  IN OUT APPLE_IDENTITY  *Identity
  )
{
  UINT64  State;
  UINTN   Index;
  UINT32  Year;
  UINT32  Week;
  UINT32  Line;
  UINT32  Rmin;
  UINT32  MlbYear;
  UINT32  MlbWeek;
  UINT32  Value;
  CHAR8   Code[8];
  UINTN   CodeLen;
  CHAR8   Mlb[16];

  //
  // Seed: FNV-1a over the 16 UUID bytes (never 0).
  //
  State = 0xCBF29CE484222325ULL;
  for (Index = 0; Index < sizeof (Identity->Uuid); Index++) {
    State ^= ((UINT8 *)&Identity->Uuid)[Index];
    State  = MultU64x64 (State, 0x100000001B3ULL);
  }

  if (State == 0) {
    State = 1;
  }

  Year = 2010 + AppleIdRandom (&State) % 4;
  Week = 1 + AppleIdRandom (&State) % 52;
  Line = AppleIdRandom (&State) % (APPLE_SERIAL_LINE_MAX + 1);
  Rmin = 0;
  if (Line > APPLE_SERIAL_LINE_REPR_MAX) {
    Rmin = (Line - APPLE_SERIAL_LINE_REPR_MAX + 67) / 68;
  }

  if (Identity->SerialSource == IdSourceDefault) {
    AsciiSPrint (
      Identity->Serial,
      sizeof (Identity->Serial),
      "%a%c%c%c%c%c%c%a",
      APPLE_MP51_COUNTRY,
      (CHAR8)('0' + Year % 10),
      (CHAR8)('0' + Week / 10),
      (CHAR8)('0' + Week % 10),
      mAppleBase34[Rmin],
      mAppleBase34[(Line - Rmin * 68) / 34],
      mAppleBase34[(Line - Rmin * 68) % 34],
      APPLE_MP51_MODEL_CODE
      );
    Identity->SerialSource = IdSourceDerived;
  }

  if (Identity->MlbSource == IdSourceDefault) {
    MlbYear = Year % 10;
    MlbWeek = Week - 1;
    if (MlbWeek == 0) {
      MlbWeek = 53;
      MlbYear = (MlbYear == 0) ? 9 : MlbYear - 1;
    }

    do {
      //
      // macserial get_ascii7: (random 0..0x7FFE) * 0x73BA1C in 32 bits,
      // at least 1000000, scaled to <= 10000000, in base 34; the first
      // three characters.
      //
      do {
        Value = (AppleIdRandom (&State) % 0x7FFF) * 0x73BA1CU;
      } while (Value < 1000000);

      while (Value > 10000000) {
        Value /= 10;
      }

      CodeLen = 0;
      Code[sizeof (Code) - 1] = '\0';
      Index = sizeof (Code) - 1;
      do {
        Code[--Index] = mAppleBase34[Value % 34];
        CodeLen++;
        Value /= 34;
      } while (Value != 0 && Index > 0);

      AsciiSPrint (
        Mlb,
        sizeof (Mlb),
        "%a%u%02u0%c%c%c%a%c",
        APPLE_MP51_COUNTRY,
        MlbYear,
        MlbWeek,
        Code[Index],
        Code[Index + 1],
        Code[Index + 2],
        APPLE_MP51_BOARD_CODE,
        mAppleBase34[AppleIdRandom (&State) % 34]
        );
    } while (CodeLen < 3 || !AppleMlbChecksumOk (Mlb, AsciiStrLen (Mlb)));

    AsciiStrCpyS (Identity->Mlb, sizeof (Identity->Mlb), Mlb);
    Identity->MlbSource = IdSourceDerived;
  }
}

//
// Serial = prefix + the 10 least-significant base-36 digits of the UUID,
// MLB = its 17 least-significant digits; the serial is therefore the
// tail of the MLB.  Digits come out least-significant first.  Only the
// values nobody gave on the QEMU command line are derived; the rest
// keep what -smbios / fw_cfg supplied.  For the MacPro5,1 model the
// serial and MLB use Apple's legacy format instead (AppleDeriveMacPro51).
//
STATIC
VOID
AppleDeriveIdentity (
  IN OUT APPLE_IDENTITY  *Identity
  )
{
  UINT8  Digits[APPLE_IDENTITY_MLB_DIGITS];
  UINT8  Number[16];
  UINTN  Generated;
  UINTN  Index;

  if (AsciiStrCmp (Identity->Model, "MacPro5,1") == 0) {
    AppleDeriveMacPro51 (Identity);
  }

  CopyMem (Number, &Identity->Uuid, sizeof (Number));
  for (Generated = 0; Generated < APPLE_IDENTITY_MLB_DIGITS; Generated++) {
    AppleDivide36 (Number, &Digits[Generated]);
  }

  if (Identity->SerialSource == IdSourceDefault) {
    CopyMem (Identity->Serial, APPLE_IDENTITY_SERIAL_PREFIX, sizeof (APPLE_IDENTITY_SERIAL_PREFIX) - 1);
    for (Index = 0; Index < APPLE_IDENTITY_SERIAL_DIGITS; Index++) {
      Identity->Serial[sizeof (APPLE_IDENTITY_SERIAL_PREFIX) - 1 + Index] = AppleBase36Digit (Digits[APPLE_IDENTITY_SERIAL_DIGITS - 1 - Index]);
    }

    Identity->Serial[sizeof (APPLE_IDENTITY_SERIAL_PREFIX) - 1 + APPLE_IDENTITY_SERIAL_DIGITS] = '\0';
    Identity->SerialSource = IdSourceDerived;
  }

  if (Identity->MlbSource == IdSourceDefault) {
    for (Index = 0; Index < APPLE_IDENTITY_MLB_DIGITS; Index++) {
      Identity->Mlb[Index] = AppleBase36Digit (Digits[APPLE_IDENTITY_MLB_DIGITS - 1 - Index]);
    }

    Identity->Mlb[APPLE_IDENTITY_MLB_DIGITS] = '\0';
    Identity->MlbSource = IdSourceDerived;
  }

  if (Identity->RomSource == IdSourceDefault) {
    CopyMem (Identity->Rom, &Identity->Uuid, sizeof (Identity->Rom));
    Identity->RomSource = IdSourceDerived;
  }
}

STATIC
CONST CHAR8 *
AppleSourceName (
  IN APPLE_ID_SOURCE  Source
  )
{
  switch (Source) {
    case IdSourceSmbios:   return "smbios";
    case IdSourceFwCfg:    return "fw_cfg";
    case IdSourceDerived:  return "derived";
    default:               return "default";
  }
}

//
// Copy an ASCII value into a fixed buffer, rejecting anything that is
// not printable ASCII or that does not fit.  Returns FALSE when rejected.
//
STATIC
BOOLEAN
AppleCopyIdString (
  OUT CHAR8       *Dest,
  IN  UINTN       DestMax,
  IN  CONST CHAR8 *Source
  )
{
  UINTN  Length;
  UINTN  Index;

  Length = AsciiStrLen (Source);
  if ((Length == 0) || (Length >= DestMax)) {
    return FALSE;
  }

  for (Index = 0; Index < Length; Index++) {
    if ((Source[Index] < 0x20) || (Source[Index] > 0x7E)) {
      return FALSE;
    }
  }

  AsciiStrCpyS (Dest, DestMax, Source);
  return TRUE;
}

STATIC
BOOLEAN
AppleIsPlaceholderString (
  IN CONST CHAR8  *String
  )
{
  //
  // Values QEMU puts in the tables when the user gave none, or that
  // carry no identity information.
  //
  if (AsciiStriCmp (String, "Not Specified") == 0) {
    return TRUE;
  }

  if (AsciiStrnCmp (String, "QEMU", 4) == 0) {
    return TRUE;
  }

  //
  // QEMU's default type 1 / type 2 product, e.g. "Standard PC (Q35 + ICH9, 2009)".
  //
  if (AsciiStrnCmp (String, "Standard PC", sizeof ("Standard PC") - 1) == 0) {
    return TRUE;
  }

  //
  // OVMF's own generic type 0 (SmbiosPlatformDxe): it substitutes this
  // literal when PcdFirmwareVersionString / PcdFirmwareVendor is unset.
  //
  if (AsciiStriCmp (String, "unknown") == 0) {
    return TRUE;
  }

  return FALSE;
}

//
// A UUID that carries identity: neither all-zero nor all-FF (both are
// used as "unset" placeholders).
//
STATIC
BOOLEAN
AppleHasRealUuid (
  IN CONST EFI_GUID  *Uuid
  )
{
  UINTN  Index;

  if (IsZeroGuid (Uuid)) {
    return FALSE;
  }

  for (Index = 0; Index < 16; Index++) {
    if (((CONST UINT8 *)Uuid)[Index] != 0xFF) {
      return TRUE;
    }
  }

  return FALSE;
}

//
// UUID byte order.
//
// A UUID given as text is converted by AsciiStrToGuid into EFI_GUID
// fields (Data1..4) with network byte order in the memory image: the
// memory bytes of that EFI_GUID are the SMBIOS "wire" order (little
// endian Data1/2/3), NOT the order the user typed.  OpenCore keeps
// Oem.SystemUuid in RAW order (OcAsciiStrToRawGuid), i.e. the memory
// bytes are exactly the text order, and from there:
//   - SMBIOS type 1 gets it byte-swapped (= wire order),
//   - DataHub SystemUUID and the NVRAM "system-id" get it raw.
// We store RAW in APPLE_IDENTITY too, so every consumer is consistent
// with OpenCore.  Note that %g of a RAW EFI_GUID prints Data1..3
// swapped (they are read as little endian integers from the written
// order bytes): print AppleUuidToRaw() of it to show the typed text.
//
STATIC
VOID
AppleUuidToRaw (
  OUT EFI_GUID        *Raw,
  IN  CONST EFI_GUID  *Uuid
  )
{
  CopyGuid (Raw, Uuid);
  Raw->Data1 = SwapBytes32 (Raw->Data1);
  Raw->Data2 = SwapBytes16 (Raw->Data2);
  Raw->Data3 = SwapBytes16 (Raw->Data3);
}

//
// Read the host (QEMU) SMBIOS tables, i.e. what -smbios type=1/2 put
// there, and take the identity values the user supplied.  Must run
// before OcSmbiosCreate(): in "Create" mode the new table only replaces
// the configuration table, so we walk the EFI_SMBIOS_PROTOCOL's records.
//
STATIC
CONST CHAR8 *
AppleSmbiosString (
  IN CONST SMBIOS_STRUCTURE  *Record,
  IN UINT8                   Index
  )
{
  CONST CHAR8  *String;
  UINTN        Offset;
  UINTN        Skipped;

  if (Index == 0) {
    return NULL;
  }

  Skipped = 1;
  String  = (CONST CHAR8 *)Record + Record->Length;

  //
  // The string set is a NUL-separated list, terminated by a double
  // NUL; strings are numbered from 1.  Offset bounds the walk since
  // the formatted area of the record does not include the strings.
  //
  Offset = 0;
  while (Offset < 512) {
    if (Skipped == Index) {
      return String;
    }

    if (*String == '\0') {
      break;
    }

    Offset += AsciiStrLen (String) + 1;
    String += AsciiStrLen (String) + 1;
    Skipped++;
  }

  return NULL;
}

STATIC
VOID
AppleReadHostSmbios (
  IN OUT APPLE_IDENTITY  *Identity
  )
{
  EFI_STATUS               Status;
  EFI_SMBIOS_PROTOCOL      *Smbios;
  EFI_SMBIOS_HANDLE        Handle;
  EFI_SMBIOS_TABLE_HEADER  *Record;
  CONST CHAR8              *Value;

  Status = gBS->LocateProtocol (&gEfiSmbiosProtocolGuid, NULL, (VOID **)&Smbios);
  if (EFI_ERROR (Status)) {
    return;
  }

  Handle = SMBIOS_HANDLE_PI_RESERVED;
  while (TRUE) {
    Status = Smbios->GetNext (Smbios, &Handle, NULL, &Record, NULL);
    if (EFI_ERROR (Status)) {
      break;
    }

    if (Record->Type == SMBIOS_TYPE_BIOS_INFORMATION) {
      Value = AppleSmbiosString (Record, ((SMBIOS_TABLE_TYPE0 *)Record)->BiosVersion);
      //
      // QEMU only fills the type 0 version from "-smbios type=0,version=".
      // Without it no type 0 comes from the host at all: OVMF's
      // SmbiosPlatformDxe then adds its own generic one, whose version is
      // the literal "unknown" (substituted for an unset
      // PcdFirmwareVersionString).  AppleIsPlaceholderString rejects that,
      // so the host default can never displace the virtual platform's own.
      //
      DEBUG ((DEBUG_INFO, "[ApplePlatform] host type 0 version=%a\n", (Value != NULL) ? Value : "<none>"));
      if ((Value != NULL) && !AppleIsPlaceholderString (Value)
           && AppleCopyIdString (Identity->BiosVersion, sizeof (Identity->BiosVersion), Value)) {
        Identity->BiosVersionSource = IdSourceSmbios;
      }
    } else if (Record->Type == SMBIOS_TYPE_SYSTEM_INFORMATION) {
      Value = AppleSmbiosString (Record, ((SMBIOS_TABLE_TYPE1 *)Record)->ProductName);
      if ((Value != NULL) && !AppleIsPlaceholderString (Value)
           && AppleCopyIdString (Identity->Model, sizeof (Identity->Model), Value)) {
        Identity->ModelSource = IdSourceSmbios;
      }

      Value = AppleSmbiosString (Record, ((SMBIOS_TABLE_TYPE1 *)Record)->SerialNumber);
      if ((Value != NULL) && !AppleIsPlaceholderString (Value)
           && AppleCopyIdString (Identity->Serial, sizeof (Identity->Serial), Value)) {
        Identity->SerialSource = IdSourceSmbios;
      }

      if (AppleHasRealUuid (&((SMBIOS_TABLE_TYPE1 *)Record)->Uuid)) {
        AppleUuidToRaw (&Identity->Uuid, &((SMBIOS_TABLE_TYPE1 *)Record)->Uuid);
        Identity->UuidSource = IdSourceSmbios;
      }
    } else if (Record->Type == SMBIOS_TYPE_BASEBOARD_INFORMATION) {
      Value = AppleSmbiosString (Record, ((SMBIOS_TABLE_TYPE2 *)Record)->ProductName);
      if ((Value != NULL) && !AppleIsPlaceholderString (Value)
           && AppleCopyIdString (Identity->BoardId, sizeof (Identity->BoardId), Value)) {
        Identity->BoardIdSource = IdSourceSmbios;
      }

      Value = AppleSmbiosString (Record, ((SMBIOS_TABLE_TYPE2 *)Record)->SerialNumber);
      if ((Value != NULL) && !AppleIsPlaceholderString (Value)
           && AppleCopyIdString (Identity->Mlb, sizeof (Identity->Mlb), Value)) {
        Identity->MlbSource = IdSourceSmbios;
      }
    }
  }
}

STATIC
BOOLEAN
AppleHexNibble (
  IN  CHAR8  Char,
  OUT UINT8  *Nibble
  )
{
  if ((Char >= '0') && (Char <= '9')) {
    *Nibble = (UINT8)(Char - '0');
  } else if ((Char >= 'a') && (Char <= 'f')) {
    *Nibble = (UINT8)(Char - 'a' + 10);
  } else if ((Char >= 'A') && (Char <= 'F')) {
    *Nibble = (UINT8)(Char - 'A' + 10);
  } else {
    return FALSE;
  }

  return TRUE;
}

//
// ROM as "52:54:00:12:34:56" (Fusion .vmx style) or "525400123456".
//
STATIC
BOOLEAN
AppleParseRom (
  IN  CONST CHAR8  *Text,
  OUT UINT8        *Rom
  )
{
  UINTN  Length;
  UINTN  Step;
  UINTN  Index;
  UINT8  Hi;
  UINT8  Lo;

  Length = AsciiStrLen (Text);
  if (Length == 17) {
    Step = 3;
  } else if (Length == 12) {
    Step = 2;
  } else {
    return FALSE;
  }

  for (Index = 0; Index < 6; Index++) {
    if (!AppleHexNibble (Text[Index * Step], &Hi)
         || !AppleHexNibble (Text[Index * Step + 1], &Lo)) {
      return FALSE;
    }

    Rom[Index] = (UINT8)((Hi << 4) | Lo);

    if ((Step == 3) && (Index < 5) && (Text[Index * Step + 2] != ':')) {
      return FALSE;
    }
  }

  return TRUE;
}

//
// One optional override through QEMU fw_cfg:
//   -fw_cfg name=opt/com.apple/<Key>,string=<Value>   (or ,file=)
// Returns TRUE when the key is present and its value is clean printable
// ASCII.  The value is NUL-terminated; QEMU's string= appends a NUL
// byte and file= content often ends in a newline: both are dropped.
//
STATIC
BOOLEAN
AppleReadFwCfgString (
  IN  CONST CHAR8  *Key,
  OUT CHAR8        *Value,
  IN  UINTN        ValueMax
  )
{
  CHAR8                Name[64];
  FIRMWARE_CONFIG_ITEM Item;
  UINTN                Size;
  UINTN                Index;
  RETURN_STATUS        Status;

  AsciiStrCpyS (Name, sizeof (Name), "opt/com.apple/");
  AsciiStrCatS (Name, sizeof (Name), Key);

  if (!QemuFwCfgIsAvailable ()) {
    return FALSE;
  }

  Status = QemuFwCfgFindFile (Name, &Item, &Size);
  if (RETURN_ERROR (Status)) {
    return FALSE;
  }

  if (Size >= ValueMax) {
    DEBUG ((DEBUG_WARN, "[ApplePlatform] fw_cfg %a ignored: %u bytes is too long\n", Name, (UINT32)Size));
    return FALSE;
  }

  //
  // Reading continues where the previous read of any item ended, so
  // the item has to be selected first.
  //
  QemuFwCfgSelectItem (Item);
  QemuFwCfgReadBytes (Size, Value);

  while ((Size > 0)
          && ((Value[Size - 1] == '\0') || (Value[Size - 1] == '\n') || (Value[Size - 1] == '\r'))) {
    Size--;
  }

  Value[Size] = '\0';

  for (Index = 0; Index < Size; Index++) {
    if ((Value[Index] < 0x20) || (Value[Index] > 0x7E)) {
      DEBUG ((DEBUG_WARN, "[ApplePlatform] fw_cfg %a ignored: not printable ASCII\n", Name));
      return FALSE;
    }
  }

  return (Size > 0);
}

//
// One string override.  Rejections keep the previous value and are
// logged, so a typo never silently changes the identity.
//
STATIC
VOID
AppleFwCfgString (
  IN  CONST CHAR8      *Key,
  OUT CHAR8            *Dest,
  IN  UINTN            DestMax,
  OUT APPLE_ID_SOURCE  *Source
  )
{
  CHAR8  Value[80];

  if (!AppleReadFwCfgString (Key, Value, sizeof (Value))) {
    return;
  }

  if (AppleCopyIdString (Dest, DestMax, Value)) {
    *Source = IdSourceFwCfg;
  } else {
    DEBUG ((
      DEBUG_WARN,
      "[ApplePlatform] fw_cfg %a rejected: needs 1..%u printable ASCII characters\n",
      Key,
      (UINT32)(DestMax - 1)
      ));
  }
}

//
// Apply the fw_cfg overrides (opt/com.apple/<key>); each key is
// independent of the others.
//
STATIC
VOID
AppleReadFwCfg (
  IN OUT APPLE_IDENTITY  *Identity
  )
{
  CHAR8    Value[80];
  EFI_GUID Uuid;

  if (!QemuFwCfgIsAvailable ()) {
    return;
  }

  AppleFwCfgString ("serial", Identity->Serial, sizeof (Identity->Serial), &Identity->SerialSource);
  AppleFwCfgString ("MLB", Identity->Mlb, sizeof (Identity->Mlb), &Identity->MlbSource);
  AppleFwCfgString ("board-id", Identity->BoardId, sizeof (Identity->BoardId), &Identity->BoardIdSource);
  AppleFwCfgString ("model", Identity->Model, sizeof (Identity->Model), &Identity->ModelSource);
  AppleFwCfgString ("bios-version", Identity->BiosVersion, sizeof (Identity->BiosVersion), &Identity->BiosVersionSource);

  if (AppleReadFwCfgString ("ROM", Value, sizeof (Value))) {
    if (AppleParseRom (Value, Identity->Rom)) {
      Identity->RomSource = IdSourceFwCfg;
    } else {
      DEBUG ((DEBUG_WARN, "[ApplePlatform] fw_cfg ROM rejected: expected 12 hex digits or xx:xx:xx:xx:xx:xx\n"));
    }
  }

  if (AppleReadFwCfgString ("system-id", Value, sizeof (Value))) {
    if (!RETURN_ERROR (AsciiStrToGuid (Value, &Uuid)) && !IsZeroGuid (&Uuid)) {
      AppleUuidToRaw (&Identity->Uuid, &Uuid);
      Identity->UuidSource = IdSourceFwCfg;
    } else {
      DEBUG ((DEBUG_WARN, "[ApplePlatform] fw_cfg system-id rejected: expected a GUID such as 5B3C9A1E-2D4F-47A8-9C61-B2E73AD5804F\n"));
    }
  }
}

//
// Publish the effective identity to the Apple NVRAM variables macOS
// reads.  OpenCore writes ROM/MLB/SSN and their HW_ twins as raw ASCII
// without a terminator; HW_BID is the board-id, system-id the 16-byte
// UUID (boot-services scope only, as OpenCore does).  All of them are
// re-written on every boot from the resolved identity, so a value given
// on the QEMU command line is never shadowed by a stale variable.
//
STATIC
VOID
AppleSetNvramIdentity (
  IN CONST APPLE_IDENTITY  *Identity
  )
{
  UINT32  Attr;
  VOID    *Value;

  Attr = EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS;

  Value = (VOID *)Identity->BoardId;
  OcSetNvramVariable ("HW_BID", &gAppleVendorVariableGuid, Attr, (UINT32)AsciiStrLen (Identity->BoardId), Value, NULL, TRUE);

  Value = (VOID *)Identity->Rom;
  OcSetNvramVariable ("HW_ROM", &gAppleVendorVariableGuid, Attr, sizeof (Identity->Rom), Value, NULL, TRUE);
  OcSetNvramVariable ("ROM", &gAppleVendorVariableGuid, Attr, sizeof (Identity->Rom), Value, NULL, TRUE);

  Value = (VOID *)Identity->Mlb;
  OcSetNvramVariable ("HW_MLB", &gAppleVendorVariableGuid, Attr, (UINT32)AsciiStrLen (Identity->Mlb), Value, NULL, TRUE);
  OcSetNvramVariable ("MLB", &gAppleVendorVariableGuid, Attr, (UINT32)AsciiStrLen (Identity->Mlb), Value, NULL, TRUE);

  Value = (VOID *)Identity->Serial;
  OcSetNvramVariable ("HW_SSN", &gAppleVendorVariableGuid, Attr, (UINT32)AsciiStrLen (Identity->Serial), Value, NULL, TRUE);
  OcSetNvramVariable ("SSN", &gAppleVendorVariableGuid, Attr, (UINT32)AsciiStrLen (Identity->Serial), Value, NULL, TRUE);

  //
  // system-id is only visible in boot services scope (OpenCore keeps
  // it out of runtime scope on purpose).
  //
  if (!IsZeroGuid (&Identity->Uuid)) {
    OcSetNvramVariable (
      "system-id",
      &gAppleVendorVariableGuid,
      EFI_VARIABLE_BOOTSERVICE_ACCESS,
      sizeof (Identity->Uuid),
      (VOID *)&Identity->Uuid,
      NULL,
      TRUE
      );
  }

  DEBUG ((DEBUG_INFO, "[ApplePlatform] NVRAM identity written\n"));
}

//
// Boot-args default when the guest has none of its own; otherwise add the slto_us
// margin to the guest's boot-args when they lack an slto_us= token.
//
STATIC CHAR8   mSltoArg[24];   // AppleSltoInit: "slto_us=<n>"
STATIC UINT64  mSltoMaxUs;     // largest slto_us the 10.6 kernel holds without overflow

//
// The 10.6 kernel (xnu-1504 ml_init_lock_timeout) keeps slto_us twice in 32 bits:
//   LockTimeOut    = (uint32_t) ns           read as `int i = LockTimeOut` by clear_wait_internal:
//                                            above INT32_MAX ns (2.147 s) the count is negative, the
//                                            retry loop ends after one try and the first contended
//                                            wait queue panics "clear_wait_internal: deadlock"
//   LockTimeOutTSC = (uint32_t) TSC ticks    above 2^32 ticks it wraps: 4 s at 1.2 GHz = 4.8e9 ticks
//                                            became 0.42 s for hw_lock spin timeouts
// slto_us=4000000 hit both (10.6.4 restore DVD: deadlock panic in AppleAHCIPort at uptime 4 s).
// So the margin is the largest value under both limits, less 3 %, capped at 2.1 s.
//
#define APPLE_SLTO_CAP_US  2100000ULL

STATIC
VOID
AppleSltoInit (
  VOID
  )
{
  UINT64  TscHz;
  UINT64  TscMaxUs;
  UINT64  SltoUs;

  TscHz      = MAX (mCpuInfo.CPUFrequency, mCpuInfo.CPUFrequencyFromTSC);
  mSltoMaxUs = MAX_INT32 / 1000;
  if (TscHz != 0) {
    TscMaxUs   = DivU64x64Remainder (MultU64x32 (MAX_UINT32, 1000000), TscHz, NULL);
    mSltoMaxUs = MIN (mSltoMaxUs, TscMaxUs);
  }

  SltoUs = MIN (APPLE_SLTO_CAP_US, DivU64x32 (MultU64x32 (mSltoMaxUs, 97), 100));
  SltoUs = MAX (DivU64x32 (SltoUs, 10000) * 10000, 250000);
  AsciiSPrint (mSltoArg, sizeof (mSltoArg), "slto_us=%Lu", SltoUs);
  AsciiSPrint (mBootArgs, sizeof (mBootArgs), "-v keepsyms=1 debug=0x108 serial=3 %a arch=x86_64", mSltoArg);
  DEBUG ((DEBUG_INFO, "[ApplePlatform] TSC %Lu Hz: kernel slto_us limit %Lu, using %a\n", TscHz, mSltoMaxUs, mSltoArg));
}

STATIC
BOOLEAN
AppleFindSlto (
  IN  CONST CHAR8  *Args,
  IN  UINTN        Length,
  OUT UINTN        *Start,
  OUT UINTN        *End,
  OUT UINT64       *Value
  )
{
  UINTN  Index;
  UINTN  Pos;

  for (Index = 0; Index + 8 <= Length; Index++) {
    if (((Index == 0) || (Args[Index - 1] == ' ')) && (CompareMem (&Args[Index], "slto_us=", 8) == 0)) {
      *Value = 0;
      for (Pos = Index + 8; (Pos < Length) && (Args[Pos] >= '0') && (Args[Pos] <= '9'); Pos++) {
        if (*Value < 1000000000000ULL) {
          *Value = *Value * 10 + (Args[Pos] - '0');
        }
      }

      *Start = Index;
      *End   = Pos;
      return TRUE;
    }
  }

  return FALSE;
}

STATIC
VOID
AppleSetNvramDefaults (
  VOID
  )
{
  EFI_STATUS  Status;
  UINT32      Attributes;
  UINTN       Size;
  UINTN       Length;
  CHAR8       *Args;
  CHAR8       *Merged;
  UINTN       Start;
  UINTN       End;
  UINT64      Value;

  AppleSltoInit ();
  Size   = 0;
  Status = gRT->GetVariable (L"boot-args", &gAppleBootVariableGuid, NULL, &Size, NULL);
  if (Status == EFI_NOT_FOUND) {
    OcSetNvramVariable (
      "boot-args",
      &gAppleBootVariableGuid,
      OPEN_CORE_NVRAM_NV_ATTR,
      AsciiStrSize (mBootArgs),
      (VOID *)mBootArgs,
      NULL,
      FALSE
      );
    DEBUG ((DEBUG_INFO, "[ApplePlatform] boot-args default written\n"));
    return;
  }

  if ((Status != EFI_BUFFER_TOO_SMALL) || (Size == 0) || (Size > 4096)) {
    DEBUG ((DEBUG_WARN, "[ApplePlatform] boot-args not read (%r, %u bytes), left as they are\n", Status, Size));
    return;
  }

  Args = AllocateZeroPool (Size + 1);
  if (Args == NULL) {
    return;
  }

  Status = gRT->GetVariable (L"boot-args", &gAppleBootVariableGuid, &Attributes, &Size, Args);
  if (EFI_ERROR (Status)) {
    FreePool (Args);
    return;
  }

  //
  // macOS nvram stores the string without a terminator; a firmware-written one has it.
  //
  Length = AsciiStrnLenS (Args, Size);
  while ((Length > 0) && (Args[Length - 1] == ' ')) {
    Length--;
  }

  if (AppleFindSlto (Args, Length, &Start, &End, &Value)) {
    if (Value <= mSltoMaxUs) {
      DEBUG ((DEBUG_INFO, "[ApplePlatform] boot-args have slto_us=%Lu, left as they are\n", Value));
      FreePool (Args);
      return;
    }

    //
    // A value the kernel overflows (above) is never the margin anyone asked for, and the
    // firmware's own former default slto_us=4000000 sits in guests' NVRAM: replace it.
    //
    Merged = AllocateZeroPool (Length + sizeof (mSltoArg));
    if (Merged == NULL) {
      FreePool (Args);
      return;
    }

    CopyMem (Merged, Args, Start);
    CopyMem (&Merged[Start], mSltoArg, AsciiStrLen (mSltoArg));
    CopyMem (&Merged[Start + AsciiStrLen (mSltoArg)], &Args[End], Length - End);
    Length = Start + AsciiStrLen (mSltoArg) + (Length - End);
    Status = gRT->SetVariable (L"boot-args", &gAppleBootVariableGuid, Attributes, Length, Merged);
    DEBUG ((DEBUG_INFO, "[ApplePlatform] boot-args slto_us=%Lu overflows the 10.6 kernel: replaced by %a (%r)\n", Value, mSltoArg, Status));
    FreePool (Merged);
    FreePool (Args);
    return;
  }

  //
  // The guest's string, a space when it is not empty, the margin; same attributes, no terminator
  // (as macOS writes it).
  //
  Merged = AllocateZeroPool (Length + 1 + sizeof (mSltoArg));
  if (Merged == NULL) {
    FreePool (Args);
    return;
  }

  CopyMem (Merged, Args, Length);
  if (Length > 0) {
    Merged[Length++] = ' ';
  }

  CopyMem (&Merged[Length], mSltoArg, AsciiStrLen (mSltoArg));
  Length += AsciiStrLen (mSltoArg);
  Status  = gRT->SetVariable (L"boot-args", &gAppleBootVariableGuid, Attributes, Length, Merged);
  DEBUG ((DEBUG_INFO, "[ApplePlatform] boot-args without slto_us: appended %a (%r)\n", mSltoArg, Status));
  FreePool (Merged);
  FreePool (Args);
}

STATIC
VOID
AppleUpdateDataHub (
  VOID
  )
{
  EFI_DATA_HUB_PROTOCOL  *DataHub;
  OC_DATA_HUB_DATA       Data;
  EFI_STATUS             Status;
  UINT64                 StartupPowerEvents;
  UINT64                 InitialTSC;

  DataHub = OcDataHubInstallProtocol (FALSE);
  if (DataHub == NULL) {
    DEBUG ((DEBUG_WARN, "[ApplePlatform] No Data Hub\n"));
    return;
  }

  ZeroMem (&Data, sizeof (Data));
  Data.PlatformName          = mMacInfo.DataHub.PlatformName;
  Data.SystemProductName     = mMacInfo.DataHub.SystemProductName;
  Data.SystemSerialNumber    = mMacInfo.Oem.SystemSerialNumber;
  Data.SystemUUID            = &mMacInfo.Oem.SystemUuid;
  Data.BoardProduct          = mMacInfo.DataHub.BoardProduct;
  //
  // The optional DataHub records are NULL when the profile has none
  // (OcDataHubLib skips NULL entries).
  //
  Data.BoardRevision         = mMacInfo.DataHub.BoardRevision;
  Data.DevicePathsSupported  = mMacInfo.DataHub.DevicePathsSupported;
  Data.SmcRevision           = mMacInfo.DataHub.SmcRevision;
  Data.SmcBranch             = mMacInfo.DataHub.SmcBranch;
  Data.SmcPlatform           = mMacInfo.DataHub.SmcPlatform;
  StartupPowerEvents         = 0;
  InitialTSC                 = 0;
  Data.StartupPowerEvents    = &StartupPowerEvents;
  Data.InitialTSC            = &InitialTSC;

  Status = UpdateDataHub (DataHub, &Data, &mCpuInfo);
  DEBUG ((DEBUG_INFO, "[ApplePlatform] DataHub %a %r\n", mMacInfo.DataHub.SystemProductName, Status));
}

//
// Log the structure types of the SMBIOS table the guest will see, so
// the firmware log shows which tables were really installed (in
// particular the Apple ones: 128 firmware information, 131 processor
// type, 134 SMC information).  The table is the one published through
// the SMBIOS configuration table, walked from its entry point to the
// end-of-table structure.
//
STATIC
VOID
AppleDumpSmbiosTypes (
  VOID
  )
{
  SMBIOS_TABLE_ENTRY_POINT  *EntryPoint;
  SMBIOS_STRUCTURE          *Structure;
  UINT8                     *Strings;
  UINTN                     Offset;
  UINTN                     Index;
  CHAR8                     Types[160];

  EntryPoint = NULL;
  if (EFI_ERROR (EfiGetSystemConfigurationTable (&gEfiSmbiosTableGuid, (VOID **)&EntryPoint)) ||
      (EntryPoint == NULL) ||
      (EntryPoint->TableAddress == 0) ||
      (EntryPoint->TableLength == 0))
  {
    DEBUG ((DEBUG_WARN, "[ApplePlatform] SMBIOS table not found\n"));
    return;
  }

  //
  // Walk the structures: each one is a header, its formatted area and
  // its string set (terminated by two NUL bytes).
  //
  Offset = 0;
  Index  = 0;
  Types[0] = '\0';
  while (Offset + sizeof (*Structure) <= EntryPoint->TableLength) {
    Structure = (SMBIOS_STRUCTURE *)(VOID *)(EntryPoint->TableAddress + Offset);
    if (Structure->Length < sizeof (*Structure)) {
      break;
    }

    if (Structure->Type == SMBIOS_TYPE_END_OF_TABLE) {
      break;
    }

    Index += AsciiSPrint (&Types[Index], sizeof (Types) - Index, "%u ", (UINT32)Structure->Type);
    if (Index >= sizeof (Types) - 8) {
      break;
    }

    //
    // Skip the formatted area and the strings.
    //
    Offset += Structure->Length;
    Strings  = (UINT8 *)(VOID *)(EntryPoint->TableAddress + Offset);
    while ((Offset + 1 < EntryPoint->TableLength) && (Strings[0] != 0 || Strings[1] != 0)) {
      Offset++;
      Strings++;
    }

    Offset += 2;
  }

  DEBUG ((DEBUG_INFO, "[ApplePlatform] SMBIOS types: %a(%u bytes)\n", Types, (UINT32)EntryPoint->TableLength));
}

STATIC
VOID
AppleUpdateSmbios (
  VOID
  )
{
  EFI_STATUS         Status;
  OC_SMBIOS_TABLE    Table;
  OC_SMBIOS_DATA     Data;
  EFI_GUID           Uuid;
  UINT8              SmcVersion[APPLE_SMBIOS_SMC_VERSION_SIZE];

  //
  // The vendor strings are not part of MAC_INFO_DATA: the virtual
  // platform is its own vendor, a real Mac model keeps the one
  // OcSmbiosLib uses for Apple models.
  //
  ZeroMem (&Data, sizeof (Data));
  //
  // 2026-12-04: every identity is a Mac model now, so the vendor is
  // "Apple Inc." as on a real Mac (OC_SMBIOS_VENDOR_NAME is "Acidanthera").
  //
  Data.BIOSVendor             = APPLE_IDENTITY_APPLE_VENDOR;
  Data.SystemManufacturer     = APPLE_IDENTITY_APPLE_VENDOR;
  Data.ChassisManufacturer    = APPLE_IDENTITY_APPLE_VENDOR;
  Data.BoardManufacturer      = APPLE_IDENTITY_APPLE_VENDOR;
  Data.BIOSVersion            = mMacInfo.Smbios.BIOSVersion;
  Data.BIOSReleaseDate        = mMacInfo.Smbios.BIOSReleaseDate;
  Data.SystemProductName      = mMacInfo.Smbios.SystemProductName;
  Data.SystemVersion          = mMacInfo.Smbios.SystemVersion;
  Data.SystemSerialNumber     = mMacInfo.Oem.SystemSerialNumber;
  CopyGuid (&Uuid, &mMacInfo.Oem.SystemUuid);
  Uuid.Data1 = SwapBytes32 (Uuid.Data1);
  Uuid.Data2 = SwapBytes16 (Uuid.Data2);
  Uuid.Data3 = SwapBytes16 (Uuid.Data3);
  Data.SystemUUID            = &Uuid;
  Data.BoardType             = mMacInfo.Smbios.BoardType;
  Data.ChassisType           = mMacInfo.Smbios.ChassisType;
  Data.SystemSKUNumber       = mMacInfo.Smbios.SystemSKUNumber;
  Data.SystemFamily          = mMacInfo.Smbios.SystemFamily;
  Data.BoardProduct          = mMacInfo.Smbios.BoardProduct;
  Data.BoardVersion          = mMacInfo.Smbios.BoardVersion;
  Data.BoardSerialNumber     = mMacInfo.Oem.Mlb;
  Data.BoardAssetTag         = mMacInfo.Smbios.BoardAssetTag;
  Data.BoardLocationInChassis = mMacInfo.Smbios.BoardLocationInChassis;
  Data.ChassisVersion        = mMacInfo.Smbios.ChassisVersion;
  Data.ChassisSerialNumber   = mMacInfo.Oem.SystemSerialNumber;
  Data.ChassisAssetTag       = mMacInfo.Smbios.ChassisAssetTag;
  Data.MemoryFormFactor      = mMacInfo.Smbios.MemoryFormFactor;
  Data.FirmwareFeatures      = mMacInfo.Smbios.FirmwareFeatures;
  Data.FirmwareFeaturesMask  = mMacInfo.Smbios.FirmwareFeaturesMask;
  Data.PlatformFeature       = mMacInfo.Smbios.PlatformFeature;
  if (mMacInfo.DataHub.SmcRevision != NULL) {
    OcSmbiosGetSmcVersion (mMacInfo.DataHub.SmcRevision, SmcVersion);
    Data.SmcVersion = SmcVersion;
  }

  Status = OcSmbiosTablePrepare (&Table);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_WARN, "[ApplePlatform] Smbios prepare %r\n", Status));
    return;
  }

  Status = OcSmbiosCreate (&Table, &Data, OcSmbiosUpdateCreate, &mCpuInfo);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_WARN, "[ApplePlatform] Smbios create %r\n", Status));
  } else {
    DEBUG ((DEBUG_INFO, "[ApplePlatform] SMBIOS %a %a\n", Data.BIOSVersion, Data.SystemProductName));
    AppleDumpSmbiosTypes ();
  }

  OcSmbiosTableFree (&Table);
}

//
// The virtual platform's SMC data (DataHub SmcRevision / SmcBranch /
// SmcPlatform and SMBIOS type 134).  The revision is what QEMU's
// isa-applesmc reports in its REV key; branch and platform name are
// the virtual platform's own, not any real Mac's.
//
STATIC CONST UINT8  mVirtualSmcRevision[OC_SMC_REVISION_SIZE] = APPLE_IDENTITY_SMC_REVISION;
STATIC CONST UINT8  mVirtualSmcBranch[OC_SMC_BRANCH_SIZE]     = { 'b', 'r', 'a', 'n', 'c', 'h', 0, 0 };
STATIC CONST UINT8  mVirtualSmcPlatform[OC_SMC_PLATFORM_SIZE] = { 'q', '3', '5', 0, 0, 0, 0, 0 };
STATIC CONST UINT32 mVirtualDevicePathsSupported             = 1;

//
// The firmware version the guest sees (SMBIOS type 0): the fixed
// version from AppleIdentity.h followed by the build date, like
// "AOVMF1.00.12122024".
//
STATIC CHAR8  mVirtualBiosVersion[32];

//
// Fill a MAC_INFO_DATA with the virtual platform profile: only what
// the guest needs to know what it is (model, board-id, firmware
// version, SMC data).  Everything a real Mac profile would add
// (board/chassis types, firmware features, ...) stays zero/NULL, so
// OcSmbiosLib keeps QEMU's own values for those fields.
//
STATIC
VOID
AppleSetVirtualProfile (
  OUT MAC_INFO_DATA  *MacInfo
  )
{
  ZeroMem (MacInfo, sizeof (*MacInfo));

  MacInfo->DataHub.PlatformName         = "platform";
  MacInfo->DataHub.SystemProductName    = APPLE_IDENTITY_MODEL;
  MacInfo->DataHub.BoardProduct         = APPLE_IDENTITY_BOARD_ID;
  MacInfo->DataHub.DevicePathsSupported = &mVirtualDevicePathsSupported;
  MacInfo->DataHub.SmcRevision          = mVirtualSmcRevision;
  MacInfo->DataHub.SmcBranch            = mVirtualSmcBranch;
  MacInfo->DataHub.SmcPlatform          = mVirtualSmcPlatform;

  //
  // __DATE__ is "Mmm DD YYYY" (ASCII); the guest only displays it.
  //
  AsciiSPrint (
    mVirtualBiosVersion,
    sizeof (mVirtualBiosVersion),
    "%a.%a",
    APPLE_IDENTITY_BIOS_VERSION,
    __DATE__
    );
  MacInfo->Smbios.BIOSVersion = mVirtualBiosVersion;
}

//
// Work out the effective identity: placeholder defaults, then what the
// host supplied with -smbios, then fw_cfg (highest priority).  Every
// field is independent, so overriding the serial alone keeps every
// other default.
//
STATIC
VOID
AppleResolveIdentity (
  OUT APPLE_IDENTITY  *Identity
  )
{
  //
  // Virtual (Fusion-like) default identity: model, board-id and the
  // system UUID are fixed firmware constants (the UUID becomes the one
  // QEMU was given with -uuid / -smbios type=1,uuid= below); serial,
  // MLB and ROM are derived from the effective UUID.
  //
  AppleCopyIdString (Identity->Model, sizeof (Identity->Model), APPLE_IDENTITY_MODEL);
  AppleCopyIdString (Identity->BoardId, sizeof (Identity->BoardId), APPLE_IDENTITY_BOARD_ID);
  AppleUuidToRaw (&Identity->Uuid, &mApplePlaceholderUuid);
  Identity->ModelSource   = IdSourceDefault;
  Identity->BoardIdSource = IdSourceDefault;
  Identity->UuidSource    = IdSourceDefault;
  Identity->SerialSource  = IdSourceDefault;
  Identity->MlbSource     = IdSourceDefault;
  Identity->RomSource     = IdSourceDefault;
  Identity->BiosVersionSource = IdSourceDefault;

  //
  // Command-line overrides; fw_cfg is applied last and both are
  // optional and independent of each other.
  //
  AppleReadHostSmbios (Identity);
  AppleReadFwCfg (Identity);

  //
  // Everything still unset is derived from the effective UUID.
  //
  AppleDeriveIdentity (Identity);
}

//
// Copy the effective identity into the MacInfo the OpenCore libraries
// consume, and re-point the product names at it.
//
STATIC
VOID
AppleApplyIdentity (
  IN OUT MAC_INFO_DATA       *MacInfo,
  IN     CONST APPLE_IDENTITY  *Identity
  )
{
  AsciiStrCpyS (MacInfo->Oem.SystemSerialNumber, OC_OEM_SERIAL_MAX, Identity->Serial);
  AsciiStrCpyS (MacInfo->Oem.Mlb, OC_OEM_SERIAL_MAX, Identity->Mlb);
  CopyMem (MacInfo->Oem.Rom, Identity->Rom, sizeof (MacInfo->Oem.Rom));
  CopyGuid (&MacInfo->Oem.SystemUuid, &Identity->Uuid);

  MacInfo->DataHub.SystemProductName = Identity->Model;
  MacInfo->Smbios.SystemProductName  = Identity->Model;

  //
  // The BIOS version is independent of the model: an explicitly given
  // one wins; otherwise the profile's own (the virtual platform's
  // "AOVMF1.00.<date>", or e.g. "144.0.0.0.0" from OcMacInfoLib when a
  // model override selected a real Mac).
  //
  if (Identity->BiosVersionSource != IdSourceDefault) {
    MacInfo->Smbios.BIOSVersion = Identity->BiosVersion;
  }
  //
  // An explicitly given board-id wins over the one the profile has
  // for this model.
  //
  if (Identity->BoardIdSource != IdSourceDefault) {
    MacInfo->DataHub.BoardProduct = Identity->BoardId;
    MacInfo->Smbios.BoardProduct  = Identity->BoardId;
  }
}

//
// AppleGraphicsPolicy (GUID A4BB4654-9F72-4BC8-93EB-659FD8708B10; members undocumented, OpenCorePkg
// Include/Apple/Protocol/AppleGraphicsPolicy.h lists 7). Mac firmware provides it. The Mac Edition
// HD 5870's EBC driver (CypLangur.efi) installs AppleFramebufferInfo and AppleGraphicsDriver only when it
// finds this protocol in Start(); without AppleFramebufferInfo the UGA display has no framebuffer for
// boot.efi and the kernel ("initialize_screen: No video"). The driver calls only member 5 (display child
// properties).
// Member 5 is implemented (below); the others return EFI_UNSUPPORTED.
//
STATIC EFI_GUID  mAppleGraphicsPolicyGuid = {
  0xA4BB4654, 0x9F72, 0x4BC8, { 0x93, 0xEB, 0x65, 0x9F, 0xD8, 0x70, 0x8B, 0x10 }
};

#define APPLE_GFX_POLICY_MEMBER(N)                                                       \
  STATIC EFI_STATUS EFIAPI AppleGfxPolicyMember##N (                                     \
    VOID *This, UINTN A1, UINTN A2, UINTN A3, UINTN A4, UINTN A5)                        \
  {                                                                                     \
    DEBUG ((DEBUG_VERBOSE, "[ApplePlatform] AppleGraphicsPolicy member " #N "\n"));     \
    return EFI_UNSUPPORTED;                                                             \
  }

APPLE_GFX_POLICY_MEMBER (1)
APPLE_GFX_POLICY_MEMBER (2)
APPLE_GFX_POLICY_MEMBER (3)
APPLE_GFX_POLICY_MEMBER (4)
STATIC EFI_DEVICE_PATH_PROPERTY_DATABASE_PROTOCOL  *mAppleDppDb;

//
// Member 5: set a property of display child <Unit> of the GPU at DevicePath. Stored as "@<Unit>,<Name>" on the
// GPU's device path in DevicePathPropertyDatabase, the per-display properties ATI framebuffer kexts read
// (CypLangur.efi sends name/compatible = "ATY,Langur", device_type = "display" and connector-type for units
// 0-2, then VRAM,memsize and AAPL,vram-memory for unit 0).
//
STATIC
EFI_STATUS
EFIAPI
AppleGfxPolicyMember5 (
  IN VOID                      *This,
  IN EFI_DEVICE_PATH_PROTOCOL  *DevicePath,
  IN CONST CHAR16              *Unit,
  IN CONST CHAR16              *Name,
  IN VOID                      *Value,
  IN UINTN                     Size
  )
{
  CHAR16      Property[64];
  EFI_STATUS  Status;

  if ((mAppleDppDb == NULL) || (DevicePath == NULL) || (Unit == NULL) || (Name == NULL) || (Value == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  UnicodeSPrint (Property, sizeof (Property), L"@%s,%s", Unit, Name);
  Status = mAppleDppDb->SetProperty (mAppleDppDb, DevicePath, Property, Value, Size);
  DEBUG ((DEBUG_INFO, "[ApplePlatform] AppleGraphicsPolicy: %s (%u bytes): %r\n", Property, Size, Status));
  return Status;
}
APPLE_GFX_POLICY_MEMBER (6)
APPLE_GFX_POLICY_MEMBER (7)

STATIC struct {
  UINTN    Revision;
  VOID     *Member[7];
} mAppleGraphicsPolicy = {
  1,
  {
    (VOID *)AppleGfxPolicyMember1, (VOID *)AppleGfxPolicyMember2, (VOID *)AppleGfxPolicyMember3,
    (VOID *)AppleGfxPolicyMember4, (VOID *)AppleGfxPolicyMember5, (VOID *)AppleGfxPolicyMember6,
    (VOID *)AppleGfxPolicyMember7
  }
};

STATIC
VOID
AppleInstallGraphicsPolicy (
  VOID
  )
{
  EFI_HANDLE  Handle;
  EFI_STATUS  Status;

  Handle = NULL;
  Status = gBS->InstallMultipleProtocolInterfaces (&Handle, &mAppleGraphicsPolicyGuid, &mAppleGraphicsPolicy, NULL);
  DEBUG ((DEBUG_INFO, "[ApplePlatform] AppleGraphicsPolicy: %r\n", Status));
}

EFI_STATUS
EFIAPI
ApplePlatformDxeEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  //
  // OcDataHubLib reads FSBFrequency & friends from this on
  // OcUpdateDataHub / OcSetDataHub.
  //
  OcCpuScanProcessor (&mCpuInfo);

  //
  // Apple's DevicePathPropertyDatabase (OpenCorePkg OcDevicePropertyLib), as on a real Mac: option ROM
  // drivers publish device properties through it (the Mac Edition HD 5870's EBC GOP CypLangur.efi
  // locates it in Start(); ATY,bin_image and friends) and boot.efi hands them to the kernel.
  //
  mAppleDppDb = OcDevicePathPropertyInstallProtocol (FALSE);
  DEBUG ((DEBUG_INFO, "[ApplePlatform] DevicePathPropertyDatabase %p\n", mAppleDppDb));
  AppleInstallGraphicsPolicy ();

  if (!PcdGetBool (PcdAppleIdentity)) {
    DEBUG ((DEBUG_INFO, "[ApplePlatform] identity off (APPLE_IDENTITY=FALSE), keeping QEMU SMBIOS\n"));
    AppleSetNvramDefaults ();
    return EFI_SUCCESS;
  }

  AppleResolveIdentity (&mIdentity);

  //
  // The model decides everything but the OEM fields (SMC revision,
  // board-id, firmware features, ...).  The virtual default is not a
  // Mac model and needs no database: its profile is our own.  A model
  // override (a real Mac model name such as "MacPro5,1") is looked up
  // in OcMacInfoLib; an unknown name makes GetMacInfo fall back to its
  // default model, which is reported by the line below instead of
  // failing the boot.
  //
  if (mIdentity.ModelSource == IdSourceDefault) {
    //
    // Default model APPLE_IDENTITY_MODEL (MacPro5,1) from the database,
    // including its Boot ROM version (144.0.0.0.0).
    //
    GetMacInfo (APPLE_IDENTITY_MODEL, &mMacInfo);
  } else if (AsciiStrCmp (mIdentity.Model, "QEMU1,1") == 0) {
    //
    // The former virtual default stays available as an override:
    // -fw_cfg name=opt/com.apple/model,string=QEMU1,,1
    //
    AppleSetVirtualProfile (&mMacInfo);
  } else {
    GetMacInfo (mIdentity.Model, &mMacInfo);
  }

  AppleApplyIdentity (&mMacInfo, &mIdentity);

  {
    //
    // mIdentity.Uuid is RAW (written order).  %g of a RAW buffer
    // prints Data1..3 byte-swapped, so print the wire-ordered copy:
    // that is what the user typed and what SMBIOS type 1 carries.
    //
    EFI_GUID  UuidText;

    AppleUuidToRaw (&UuidText, &mIdentity.Uuid);
    DEBUG ((
      DEBUG_INFO,
      "[ApplePlatform] serial=%a (%a) mlb=%a (%a) board-id=%a (%a) model=%a (%a) bios-version=%a (%a) rom=%02x:%02x:%02x:%02x:%02x:%02x (%a) uuid=%g (%a)\n",
      mIdentity.Serial,
      AppleSourceName (mIdentity.SerialSource),
      mIdentity.Mlb,
      AppleSourceName (mIdentity.MlbSource),
      mIdentity.BoardId,
      AppleSourceName (mIdentity.BoardIdSource),
      mIdentity.Model,
      AppleSourceName (mIdentity.ModelSource),
      mMacInfo.Smbios.BIOSVersion,
      AppleSourceName (mIdentity.BiosVersionSource),
      mIdentity.Rom[0],
      mIdentity.Rom[1],
      mIdentity.Rom[2],
      mIdentity.Rom[3],
      mIdentity.Rom[4],
      mIdentity.Rom[5],
      AppleSourceName (mIdentity.RomSource),
      &UuidText,
      AppleSourceName (mIdentity.UuidSource)
      ));
  }

  AppleSetNvramDefaults ();
  AppleSetNvramIdentity (&mIdentity);
  AppleUpdateDataHub ();
  AppleUpdateSmbios ();

  return EFI_SUCCESS;
}

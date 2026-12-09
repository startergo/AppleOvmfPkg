/** @file
  Apple boot policy for the platform BDS: boot Mac OS X from its HFS+ volume.

  On real Macs the firmware boots the "blessed" system: the HFS+ volume header
  (finderInfo) names a blessed folder (System/Library/CoreServices) and a blessed
  file (boot.efi). OpenHfsPlus exports this through the EFI_FILE_PROTOCOL GetInfo
  Apple blessed-info GUIDs as a full device path. This file:
    1. registers the blessed boot.efi as the "Mac OS X" Boot#### option (front of BootOrder)
    2. boots it when BDS runs out of options (PlatformBootManagerUnableToBoot)
    3. boots the Recovery HD instead when Cmd-R is held at startup, as on a real Mac,
       when macOS set the NVRAM variable recovery-boot-mode (nvram recovery-boot-mode=unused),
       or when QEMU passes -fw_cfg name=opt/com.apple/boot-recovery,string=yes

  Copyright (c) 2024, Apple OvmfPkg project
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include "BdsPlatform.h"
#include <Guid/AppleBless.h>
#include <Guid/AppleVariable.h>
#include <Protocol/DevicePathPropertyDatabase.h>
#include <Library/QemuFwCfgSimpleParserLib.h>

#define APPLE_BOOT_OPTION_DESC  L"Mac OS X"
#define APPLE_CORESERVICES_BOOT L"\\System\\Library\\CoreServices\\boot.efi"
#define APPLE_BLESSED_BOOT_EFI  L"\\boot.efi"
#define APPLE_RECOVERY_BOOT     L"\\com.apple.recovery.boot\\boot.efi"
#define APPLE_RECOVERY_DESC     L"Recovery HD"
#define APPLE_RECOVERY_FWCFG    "opt/com.apple/boot-recovery"
#define APPLE_RECOVERY_WAIT_MS  300
#define APPLE_RECOVERY_NVRAM    L"recovery-boot-mode"

/**
  Return the device path of the blessed system file / folder on an HFS+ volume.

  @param  Root      Root directory of the volume.
  @param  InfoGuid  gAppleBlessedSystemFileInfoGuid or gAppleBlessedSystemFolderInfoGuid.
  @param  Path      Device path of the blessed file / folder (allocated; caller frees).
**/
STATIC
EFI_STATUS
AppleGetBlessedPath (
  IN  EFI_FILE_PROTOCOL          *Root,
  IN  EFI_GUID                   *InfoGuid,
  OUT EFI_DEVICE_PATH_PROTOCOL  **Path
  )
{
  EFI_STATUS  Status;
  UINTN       Size;
  VOID        *Buffer;

  *Path  = NULL;
  Size   = 0;
  Buffer = NULL;
  Status = Root->GetInfo (Root, InfoGuid, &Size, Buffer);
  if (Status != EFI_BUFFER_TOO_SMALL) {
    return EFI_NOT_FOUND;
  }

  Buffer = AllocatePool (Size);
  if (Buffer == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  Status = Root->GetInfo (Root, InfoGuid, &Size, Buffer);
  if (EFI_ERROR (Status)) {
    FreePool (Buffer);
    return Status;
  }

  *Path = Buffer;
  return EFI_SUCCESS;
}

/**
  Return the last file-path node of a device path, or NULL.
**/
STATIC
FILEPATH_DEVICE_PATH *
AppleLastFilePathNode (
  IN EFI_DEVICE_PATH_PROTOCOL  *Dp
  )
{
  FILEPATH_DEVICE_PATH  *Node;
  FILEPATH_DEVICE_PATH  *Last;

  Last = NULL;
  for (Node = (FILEPATH_DEVICE_PATH *)Dp; !IsDevicePathEnd (Node); Node = (FILEPATH_DEVICE_PATH *)NextDevicePathNode (Node)) {
    if ((DevicePathType (Node) == MEDIA_DEVICE_PATH) && (DevicePathSubType (Node) == MEDIA_FILEPATH_DP)) {
      Last = Node;
    }
  }

  return Last;
}

/**
  Check that a file exists on a volume by opening it read-only.
**/
STATIC
BOOLEAN
AppleFileExists (
  IN EFI_FILE_PROTOCOL  *Root,
  IN CHAR16             *FileName
  )
{
  EFI_STATUS        Status;
  EFI_FILE_PROTOCOL *File;

  Status = Root->Open (Root, &File, FileName, EFI_FILE_MODE_READ, 0);
  if (EFI_ERROR (Status)) {
    return FALSE;
  }

  File->Close (File);
  return TRUE;
}

/**
  Find Mac OS X's boot.efi on a volume, the Apple way:
    1. the blessed system file (HFS+ volume header finderInfo) -> that file
    2. the blessed system folder + "\boot.efi"
    3. fallback \System\Library\CoreServices\boot.efi

  @param  VolumeHandle  Handle the Simple File System lives on.
  @param  Fs            Simple File System protocol.
  @param  BootEfiPath   Device path of boot.efi (allocated; caller frees).
**/
STATIC
EFI_STATUS
AppleFindBootEfi (
  IN  EFI_HANDLE                       VolumeHandle,
  IN  EFI_SIMPLE_FILE_SYSTEM_PROTOCOL  *Fs,
  OUT EFI_DEVICE_PATH_PROTOCOL         **BootEfiPath
  )
{
  EFI_STATUS               Status;
  EFI_FILE_PROTOCOL        *Root;
  EFI_DEVICE_PATH_PROTOCOL *Blessed;
  EFI_DEVICE_PATH_PROTOCOL *Candidate;
  EFI_DEVICE_PATH_PROTOCOL *FileNode;
  FILEPATH_DEVICE_PATH     *FilePathNode;
  BOOLEAN                  Found;

  *BootEfiPath = NULL;
  Status       = Fs->OpenVolume (Fs, &Root);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  //
  // A Recovery HD (only \com.apple.recovery.boot, which its volume header blesses) is not
  // the system to boot; it is started only on request (AppleBootRecoveryIfRequested).
  //
  if (AppleFileExists (Root, APPLE_RECOVERY_BOOT) && !AppleFileExists (Root, APPLE_CORESERVICES_BOOT)) {
    Root->Close (Root);
    return EFI_NOT_FOUND;
  }

  //
  // 1. Blessed system file: the returned device path points at the file itself.
  //
  Blessed = NULL;
  Status  = AppleGetBlessedPath (Root, &gAppleBlessedSystemFileInfoGuid, &Blessed);
  if (!EFI_ERROR (Status)) {
    FilePathNode = AppleLastFilePathNode (Blessed);
    Found        = (FilePathNode != NULL) && AppleFileExists (Root, FilePathNode->PathName);
    if (Found) {
      *BootEfiPath = Blessed;
    } else {
      FreePool (Blessed);
    }
  }

  //
  // 2. Blessed system folder: append \boot.efi.
  //
  if (*BootEfiPath == NULL) {
    Blessed = NULL;
    Status  = AppleGetBlessedPath (Root, &gAppleBlessedSystemFolderInfoGuid, &Blessed);
    if (!EFI_ERROR (Status)) {
      FileNode  = FileDevicePath (NULL, APPLE_BLESSED_BOOT_EFI);
      Candidate = AppendDevicePathNode (Blessed, FileNode);
      FreePool (FileNode);
      FreePool (Blessed);
      FilePathNode = AppleLastFilePathNode (Candidate);
      Found        = (FilePathNode != NULL) && AppleFileExists (Root, FilePathNode->PathName);
      if (Found) {
        *BootEfiPath = Candidate;
      } else {
        FreePool (Candidate);
      }
    }
  }

  //
  // 3. Fallback: the standard CoreServices location.
  //
  if ((*BootEfiPath == NULL) && AppleFileExists (Root, APPLE_CORESERVICES_BOOT)) {
    *BootEfiPath = FileDevicePath (VolumeHandle, APPLE_CORESERVICES_BOOT);
  }

  Root->Close (Root);

  return (*BootEfiPath != NULL) ? EFI_SUCCESS : EFI_NOT_FOUND;
}

//
// Device path of the volume the "Mac OS X" option was found on (AppleRegisterMacBootOption).
//
STATIC EFI_DEVICE_PATH_PROTOCOL  *mAppleSystemVolume = NULL;

/**
  Register the blessed Mac OS X system as a boot option, first in BootOrder.

  @retval EFI_SUCCESS   Boot option registered.
**/
EFI_STATUS
AppleRegisterMacBootOption (
  VOID
  )
{
  EFI_STATUS                      Status;
  EFI_HANDLE                      *Handles;
  UINTN                           HandleCount;
  UINTN                           Index;
  EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *Fs;
  EFI_DEVICE_PATH_PROTOCOL        *BootEfiPath;
  EFI_BOOT_MANAGER_LOAD_OPTION    Option;
  CHAR16                          *PathText;

  Handles     = NULL;
  HandleCount = 0;
  BootEfiPath = NULL;

  Status = gBS->LocateHandleBuffer (
                  ByProtocol,
                  &gEfiSimpleFileSystemProtocolGuid,
                  NULL,
                  &HandleCount,
                  &Handles
                  );
  if (EFI_ERROR (Status)) {
    return Status;
  }

  for (Index = 0; (Index < HandleCount) && (BootEfiPath == NULL); Index++) {
    Fs = NULL;
    Status = gBS->HandleProtocol (Handles[Index], &gEfiSimpleFileSystemProtocolGuid, (VOID **)&Fs);
    if (EFI_ERROR (Status) || (Fs == NULL)) {
      continue;
    }

    AppleFindBootEfi (Handles[Index], Fs, &BootEfiPath);
    if ((BootEfiPath != NULL) && (mAppleSystemVolume == NULL)) {
      mAppleSystemVolume = DuplicateDevicePath (DevicePathFromHandle (Handles[Index]));
    }
  }

  FreePool (Handles);

  if (BootEfiPath == NULL) {
    DEBUG ((DEBUG_INFO, "[AppleBoot] No blessed Mac OS X system found\n"));
    return EFI_NOT_FOUND;
  }

  PathText = ConvertDevicePathToText (BootEfiPath, TRUE, TRUE);
  DEBUG ((DEBUG_INFO, "[AppleBoot] Mac OS X boot.efi: %s\n", (PathText != NULL) ? PathText : L"<no text>"));
  if (PathText != NULL) {
    FreePool (PathText);
  }

  Status = EfiBootManagerInitializeLoadOption (
             &Option,
             LoadOptionNumberUnassigned,
             LoadOptionTypeBoot,
             LOAD_OPTION_ACTIVE,
             APPLE_BOOT_OPTION_DESC,
             BootEfiPath,
             NULL,
             0
             );
  FreePool (BootEfiPath);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  //
  // Position 0: the Mac OS X option becomes the first entry of BootOrder.
  //
  Status = EfiBootManagerAddLoadOptionVariable (&Option, 0);
  EfiBootManagerFreeLoadOption (&Option);

  return Status;
}

/**
  TRUE when the two device paths name the same disk: equal up to their first
  media (HD / CD-ROM) node.
**/
STATIC
BOOLEAN
AppleSameDisk (
  IN EFI_DEVICE_PATH_PROTOCOL  *A,
  IN EFI_DEVICE_PATH_PROTOCOL  *B
  )
{
  while (!IsDevicePathEnd (A) && !IsDevicePathEnd (B)) {
    if (DevicePathType (A) == MEDIA_DEVICE_PATH) {
      return DevicePathType (B) == MEDIA_DEVICE_PATH;
    }

    if ((DevicePathNodeLength (A) != DevicePathNodeLength (B)) ||
        (CompareMem (A, B, DevicePathNodeLength (A)) != 0))
    {
      return FALSE;
    }

    A = NextDevicePathNode (A);
    B = NextDevicePathNode (B);
  }

  return FALSE;
}

/**
  TRUE when Cmd-R (left or right Command key + R) is held at startup: read the
  keystrokes the console has queued, and those arriving within a short window
  (the USB keyboard reports a held key once it is connected, then repeats it).
**/
STATIC
BOOLEAN
AppleCmdRHeld (
  VOID
  )
{
  EFI_STATUS                         Status;
  EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL  *InEx;
  EFI_KEY_DATA                       Key;
  UINTN                              Waited;
  UINT32                             Shift;

  if (gST->ConsoleInHandle == NULL) {
    return FALSE;
  }

  Status = gBS->HandleProtocol (gST->ConsoleInHandle, &gEfiSimpleTextInputExProtocolGuid, (VOID **)&InEx);
  if (EFI_ERROR (Status)) {
    return FALSE;
  }

  for (Waited = 0; Waited <= APPLE_RECOVERY_WAIT_MS; Waited += 10) {
    while (!EFI_ERROR (InEx->ReadKeyStrokeEx (InEx, &Key))) {
      Shift = Key.KeyState.KeyShiftState;
      DEBUG ((DEBUG_INFO, "[AppleBoot] startup key %04x/%04x shift %08x\n", Key.Key.ScanCode, Key.Key.UnicodeChar, Shift));
      if (((Shift & EFI_SHIFT_STATE_VALID) != 0) &&
          ((Shift & (EFI_LEFT_LOGO_PRESSED | EFI_RIGHT_LOGO_PRESSED)) != 0) &&
          ((Key.Key.UnicodeChar == L'r') || (Key.Key.UnicodeChar == L'R')))
      {
        return TRUE;
      }
    }

    gBS->Stall (10 * 1000);
  }

  return FALSE;
}

/**
  TRUE when macOS asked for a Recovery boot through the NVRAM variable
  recovery-boot-mode (Apple boot GUID). The variable is deleted here, so the
  request is one-time, and so the system's boot.efi never sees it: 10.9's
  boot.efi takes a #GP in its own recovery-boot-mode handling on this firmware.
**/
STATIC
BOOLEAN
AppleRecoveryNvramRequested (
  VOID
  )
{
  EFI_STATUS  Status;
  UINT32      Attributes;
  UINTN       Size;
  CHAR8       Value[32];

  Size   = sizeof (Value) - 1;
  Status = gRT->GetVariable (APPLE_RECOVERY_NVRAM, &gAppleBootVariableGuid, &Attributes, &Size, Value);
  if (Status == EFI_BUFFER_TOO_SMALL) {
    Size = 0;
  } else if (EFI_ERROR (Status)) {
    return FALSE;
  }

  Value[MIN (Size, sizeof (Value) - 1)] = '\0';
  Status = gRT->SetVariable (APPLE_RECOVERY_NVRAM, &gAppleBootVariableGuid, 0, 0, NULL);
  DEBUG ((DEBUG_INFO, "[AppleBoot] Recovery requested by NVRAM recovery-boot-mode=%a (deleted: %r)\n", Value, Status));
  return TRUE;
}

/**
  Boot the Recovery HD (\com.apple.recovery.boot\boot.efi) when Cmd-R is held at
  startup, when NVRAM recovery-boot-mode is set, or when QEMU passes
  opt/com.apple/boot-recovery = yes. The Recovery HD
  on the disk of the "Mac OS X" option is preferred. The boot is one-time: BootOrder
  is not changed. Returns only when nothing was requested, no Recovery HD exists or
  its boot.efi returned; BDS then continues as usual.
**/
VOID
AppleBootRecoveryIfRequested (
  VOID
  )
{
  EFI_STATUS                       Status;
  BOOLEAN                          FwCfg;
  BOOLEAN                          Requested;
  EFI_HANDLE                       *Handles;
  UINTN                            HandleCount;
  UINTN                            Index;
  EFI_SIMPLE_FILE_SYSTEM_PROTOCOL  *Fs;
  EFI_FILE_PROTOCOL                *Root;
  EFI_DEVICE_PATH_PROTOCOL         *Volume;
  EFI_HANDLE                       Chosen;
  BOOLEAN                          ChosenSameDisk;
  BOOLEAN                          SameDisk;
  EFI_DEVICE_PATH_PROTOCOL         *BootEfiPath;
  EFI_BOOT_MANAGER_LOAD_OPTION     Option;
  CHAR16                           *PathText;

  //
  // The NVRAM request is consumed (deleted) whether or not another trigger also fired.
  //
  Requested = AppleRecoveryNvramRequested ();
  if (Requested) {
    // already logged
  } else if (!RETURN_ERROR (QemuFwCfgParseBool (APPLE_RECOVERY_FWCFG, &FwCfg)) && FwCfg) {
    DEBUG ((DEBUG_INFO, "[AppleBoot] Recovery requested by fw_cfg %a\n", APPLE_RECOVERY_FWCFG));
    Requested = TRUE;
  } else if (AppleCmdRHeld ()) {
    DEBUG ((DEBUG_INFO, "[AppleBoot] Recovery requested: Cmd-R held\n"));
    Requested = TRUE;
  }

  if (!Requested) {
    return;
  }

  Handles     = NULL;
  HandleCount = 0;
  Status      = gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleFileSystemProtocolGuid, NULL, &HandleCount, &Handles);
  if (EFI_ERROR (Status)) {
    return;
  }

  Chosen         = NULL;
  ChosenSameDisk = FALSE;
  for (Index = 0; Index < HandleCount; Index++) {
    Status = gBS->HandleProtocol (Handles[Index], &gEfiSimpleFileSystemProtocolGuid, (VOID **)&Fs);
    if (EFI_ERROR (Status) || EFI_ERROR (Fs->OpenVolume (Fs, &Root))) {
      continue;
    }

    if (AppleFileExists (Root, APPLE_RECOVERY_BOOT)) {
      Volume   = DevicePathFromHandle (Handles[Index]);
      SameDisk = (mAppleSystemVolume != NULL) && (Volume != NULL) && AppleSameDisk (Volume, mAppleSystemVolume);
      if ((Chosen == NULL) || (SameDisk && !ChosenSameDisk)) {
        Chosen         = Handles[Index];
        ChosenSameDisk = SameDisk;
      }
    }

    Root->Close (Root);
  }

  if (Chosen == NULL) {
    FreePool (Handles);
    DEBUG ((DEBUG_INFO, "[AppleBoot] Recovery requested, but no Recovery HD found\n"));
    return;
  }

  BootEfiPath = FileDevicePath (Chosen, APPLE_RECOVERY_BOOT);
  FreePool (Handles);
  if (BootEfiPath == NULL) {
    return;
  }

  PathText = ConvertDevicePathToText (BootEfiPath, TRUE, TRUE);
  DEBUG ((DEBUG_INFO, "[AppleBoot] Booting Recovery HD: %s\n", (PathText != NULL) ? PathText : L"<no text>"));
  if (PathText != NULL) {
    FreePool (PathText);
  }

  Status = EfiBootManagerInitializeLoadOption (
             &Option,
             LoadOptionNumberUnassigned,
             LoadOptionTypeBoot,
             LOAD_OPTION_ACTIVE,
             APPLE_RECOVERY_DESC,
             BootEfiPath,
             NULL,
             0
             );
  FreePool (BootEfiPath);
  if (EFI_ERROR (Status)) {
    return;
  }

  //
  // boot.efi needs ConsoleControl + GOP on the console handle (idempotent).
  //
  AppleConsoleSetup ();
  EfiBootManagerBoot (&Option);
  DEBUG ((DEBUG_INFO, "[AppleBoot] Recovery HD boot returned: %r\n", Option.Status));
  EfiBootManagerFreeLoadOption (&Option);
}

/**
  Mark every PCI USB host controller (UHCI, OHCI, EHCI, xHCI) as built-in Mac USB,
  as Apple's firmware does: the device property AAPL,clock-id, handed to macOS by
  boot.efi through the DevicePathPropertyDatabase. With it, macOS keeps the
  controller across sleep (it pauses the bus) instead of unplugging it, which a
  non-built-in controller does not survive on wake.
**/
VOID
AppleUsbProperties (
  VOID
  )
{
  EFI_STATUS                                   Status;
  EFI_DEVICE_PATH_PROPERTY_DATABASE_PROTOCOL  *Dppdb;
  EFI_HANDLE                                   *Handles;
  UINTN                                        HandleCount;
  UINTN                                        Index;
  EFI_PCI_IO_PROTOCOL                          *PciIo;
  UINT8                                        ClassCode[3];
  EFI_DEVICE_PATH_PROTOCOL                     *DevicePath;
  UINT8                                        ClockId;
  CHAR16                                       *PathText;

  Status = gBS->LocateProtocol (&gEfiDevicePathPropertyDatabaseProtocolGuid, NULL, (VOID **)&Dppdb);
  if (EFI_ERROR (Status)) {
    return;
  }

  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiPciIoProtocolGuid, NULL, &HandleCount, &Handles);
  if (EFI_ERROR (Status)) {
    return;
  }

  ClockId = 1;
  for (Index = 0; Index < HandleCount; Index++) {
    Status = gBS->HandleProtocol (Handles[Index], &gEfiPciIoProtocolGuid, (VOID **)&PciIo);
    if (EFI_ERROR (Status)) {
      continue;
    }

    //
    // Class code bytes at 0x09..0x0B: programming interface, subclass, base class.
    // Serial bus (0x0C) / USB (0x03).
    //
    Status = PciIo->Pci.Read (PciIo, EfiPciIoWidthUint8, PCI_CLASSCODE_OFFSET, sizeof (ClassCode), ClassCode);
    if (EFI_ERROR (Status) || (ClassCode[2] != PCI_CLASS_SERIAL) || (ClassCode[1] != PCI_CLASS_SERIAL_USB)) {
      continue;
    }

    DevicePath = DevicePathFromHandle (Handles[Index]);
    if (DevicePath == NULL) {
      continue;
    }

    Status   = Dppdb->SetProperty (Dppdb, DevicePath, L"AAPL,clock-id", &ClockId, sizeof (ClockId));
    PathText = ConvertDevicePathToText (DevicePath, TRUE, TRUE);
    DEBUG ((
      DEBUG_INFO,
      "[AppleBoot] USB controller %s (prog-if %02x): AAPL,clock-id <%02x>: %r\n",
      (PathText != NULL) ? PathText : L"<no text>",
      ClassCode[0],
      ClockId,
      Status
      ));
    if (PathText != NULL) {
      FreePool (PathText);
    }
  }

  FreePool (Handles);
}

/**
  Boot Mac OS X via its registered boot option. Called from PlatformBootManagerUnableToBoot.

  @retval EFI_SUCCESS   boot.efi was started (and returned).
**/
STATIC CONST CHAR8 *mAppleMemTypeNames[] = {
  "Reserved", "LoaderCode", "LoaderData", "BootCode", "BootData",
  "RuntimeCode", "RuntimeData", "Conventional", "Unusable", "ACPIReclaim",
  "ACPINvs", "Mmio", "MmioPort", "PalCode", "Persist"
};

/**
  DEBUG-dump every memory descriptor starting below Limit, so that the low
  memory boot.efi needs for the kernel can be inspected in the debug log.

  @param  Limit  Dump descriptors starting below this address.
**/
STATIC
VOID
AppleDumpLowMemory (
  IN UINTN  Limit
  )
{
  EFI_STATUS             Status;
  UINTN                  MapSize;
  EFI_MEMORY_DESCRIPTOR  *Map;
  EFI_MEMORY_DESCRIPTOR  *Desc;
  UINTN                  DescSize;
  UINT32                 DescVersion;

  MapSize = 0;
  Map     = NULL;
  Status  = gBS->GetMemoryMap (&MapSize, NULL, NULL, &DescSize, &DescVersion);
  if (Status != EFI_BUFFER_TOO_SMALL) {
    return;
  }

  Map = AllocatePool (MapSize);
  if (Map == NULL) {
    return;
  }

  Status = gBS->GetMemoryMap (&MapSize, Map, NULL, &DescSize, &DescVersion);
  if (EFI_ERROR (Status)) {
    FreePool (Map);
    return;
  }

  for (Desc = Map; (UINT8 *)Desc < (UINT8 *)Map + MapSize; Desc = (EFI_MEMORY_DESCRIPTOR *)((UINT8 *)Desc + DescSize)) {
    if (Desc->PhysicalStart >= Limit) {
      continue;
    }
    DEBUG ((
      DEBUG_INFO,
      "[AppleMem] %016lx %8lx pages type %2d %-12a attr %016lx\n",
      Desc->PhysicalStart,
      Desc->NumberOfPages,
      Desc->Type,
      (Desc->Type < 15) ? mAppleMemTypeNames[Desc->Type] : "?",
      Desc->Attribute
      ));
  }

  FreePool (Map);
}

/**
  TRUE if the Mac OS X kernel (xnu-1456/1504, i386_vm_init) treats memory of this
  descriptor as usable: Loader/BootServices code and data, and conventional memory,
  without the runtime attribute.
**/
STATIC
BOOLEAN
AppleKernelFreeType (
  IN CONST EFI_MEMORY_DESCRIPTOR  *Desc
  )
{
  if ((Desc->Attribute & EFI_MEMORY_RUNTIME) != 0) {
    return FALSE;
  }

  return (BOOLEAN)(  (Desc->Type == EfiLoaderCode) || (Desc->Type == EfiLoaderData)
                  || (Desc->Type == EfiBootServicesCode) || (Desc->Type == EfiBootServicesData)
                  || (Desc->Type == EfiConventionalMemory));
}

/**
  Work around a Mac OS X 10.6 kernel bug that gives one low page out twice.

  i386_vm_init (xnu-1456 and xnu-1504, osfmk/i386/i386_vm_init.c) builds its first
  physical region from the first usable descriptor and marks it all allocated
  (alloc = end). When the next descriptor is contiguous, usable and exactly one page,
  it is merged by moving only `end`, so the region's last page lies between alloc and
  end: pmap_next_page() hands it out, and pmap_lowmem_finalize() later frees the whole
  first region to the VM as well. The page then belongs to two owners and the kernel
  corrupts itself (seen on the 10.6.4 Mac Pro 2010 restore DVD: a lock on page 0x86000
  overwritten by IOKit strings while kexts load from the mkext).

  On OVMF the one-page descriptor is MpInitLib's DXE AP wakeup buffer (BootServicesData
  at 0x87000, right after conventional 0x0-0x86FFF); real Macs have no such layout.
  Reserving the last page of the first usable descriptor ends the first region before
  the one-page descriptor, so no page is counted twice. Costs one page below 1 MB.
**/
VOID
AppleReserveLowMemoryPage (
  VOID
  )
{
  EFI_STATUS             Status;
  UINTN                  MapSize;
  EFI_MEMORY_DESCRIPTOR  *Map;
  EFI_MEMORY_DESCRIPTOR  *Desc;
  EFI_MEMORY_DESCRIPTOR  *First;
  EFI_MEMORY_DESCRIPTOR  *Next;
  UINTN                  DescSize;
  UINT32                 DescVersion;
  EFI_PHYSICAL_ADDRESS   FirstEnd;
  EFI_PHYSICAL_ADDRESS   Page;

  MapSize = 0;
  Status  = gBS->GetMemoryMap (&MapSize, NULL, NULL, &DescSize, &DescVersion);
  if (Status != EFI_BUFFER_TOO_SMALL) {
    return;
  }

  MapSize += 4 * DescSize;
  Map      = AllocatePool (MapSize);
  if (Map == NULL) {
    return;
  }

  Status = gBS->GetMemoryMap (&MapSize, Map, NULL, &DescSize, &DescVersion);
  if (EFI_ERROR (Status)) {
    FreePool (Map);
    return;
  }

  //
  // The kernel's first region: the lowest usable descriptor whose last page is at or
  // above I386_LOWMEM_RESERVED (3 pages on x86_64, 0x18 on i386; 0x18 covers both).
  //
  First = NULL;
  for (Desc = Map; (UINT8 *)Desc < (UINT8 *)Map + MapSize; Desc = NEXT_MEMORY_DESCRIPTOR (Desc, DescSize)) {
    if (!AppleKernelFreeType (Desc) || (Desc->PhysicalStart >= BASE_1MB)) {
      continue;
    }

    if (Desc->PhysicalStart + EFI_PAGES_TO_SIZE (Desc->NumberOfPages) <= EFI_PAGES_TO_SIZE (0x18)) {
      continue;
    }

    if ((First == NULL) || (Desc->PhysicalStart < First->PhysicalStart)) {
      First = Desc;
    }
  }

  Next = NULL;
  if (First != NULL) {
    FirstEnd = First->PhysicalStart + EFI_PAGES_TO_SIZE (First->NumberOfPages);
    for (Desc = Map; (UINT8 *)Desc < (UINT8 *)Map + MapSize; Desc = NEXT_MEMORY_DESCRIPTOR (Desc, DescSize)) {
      if ((Desc->PhysicalStart == FirstEnd) && AppleKernelFreeType (Desc) && (Desc->NumberOfPages == 1)) {
        Next = Desc;
        break;
      }
    }
  }

  if (Next == NULL) {
    FreePool (Map);
    return;
  }

  Page = FirstEnd - EFI_PAGE_SIZE;
  if ((First->Type != EfiConventionalMemory) || (First->NumberOfPages < 2)) {
    DEBUG ((DEBUG_WARN, "[AppleMem] low page %lx would be given out twice by the 10.6 kernel; cannot reserve it (type %d)\n", Page, First->Type));
    FreePool (Map);
    return;
  }

  Status = gBS->AllocatePages (AllocateAddress, EfiReservedMemoryType, 1, &Page);
  DEBUG ((
    EFI_ERROR (Status) ? DEBUG_WARN : DEBUG_INFO,
    "[AppleMem] reserved low page %lx before one-page type %d at %lx (10.6 kernel double-use): %r\n",
    Page,
    Next->Type,
    Next->PhysicalStart,
    Status
    ));
  FreePool (Map);
}

EFI_STATUS
AppleBootMac (
  VOID
  )
{
  EFI_STATUS                    Status;
  EFI_BOOT_MANAGER_LOAD_OPTION  *BootOptions;
  UINTN                         BootOptionCount;
  UINTN                         Index;

  BootOptions = EfiBootManagerGetLoadOptions (&BootOptionCount, LoadOptionTypeBoot);
  if (BootOptions == NULL) {
    return EFI_NOT_FOUND;
  }

  for (Index = 0; Index < BootOptionCount; Index++) {
    if ((BootOptions[Index].Description == NULL) ||
        (StrCmp (BootOptions[Index].Description, APPLE_BOOT_OPTION_DESC) != 0))
    {
      continue;
    }

    //
    // boot.efi needs ConsoleControl + GOP on the console handle (idempotent).
    //
    AppleConsoleSetup ();
    AppleDumpLowMemory (SIZE_256MB);
    DEBUG ((DEBUG_INFO, "[AppleBoot] Booting Mac OS X\n"));
    EfiBootManagerBoot (&BootOptions[Index]);
    Status = BootOptions[Index].Status;
    EfiBootManagerFreeLoadOptions (BootOptions, BootOptionCount);
    return Status;
  }

  EfiBootManagerFreeLoadOptions (BootOptions, BootOptionCount);
  return EFI_NOT_FOUND;
}

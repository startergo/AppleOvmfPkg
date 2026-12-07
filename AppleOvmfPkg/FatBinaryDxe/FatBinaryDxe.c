/** @file
  Apple "fat" (universal) EFI binary support.

  Mac OS X 10.6's boot.efi is a universal EFI binary: a fat header (signature
  0x0EF1FAB9) followed by a table of architectures and the i386 and x86_64 PE
  images. DxeCore's LoadImage has no support for this format and rejects the
  image with EFI_UNSUPPORTED, so this driver wraps gBS->LoadImage (the way
  OpenCorePkg's OcBootManagementLib/ImageLoader.c does) to select the x86_64
  slice before the real LoadImage sees the buffer.

  When the caller passes a device path without a source buffer (the usual
  LoadImage(BootPolicy, ..., DevicePath, NULL, 0, &Handle) form), the file is
  read here, sliced, and passed to the original LoadImage as a source buffer
  together with the original device path, so LoadedImage->FilePath keeps
  pointing at the file on disk.

  Copyright (c) 2024, Apple OvmfPkg project
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Library/DebugLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/DevicePathLib.h>
#include <Library/BaseLib.h>
#include <Protocol/SimpleFileSystem.h>
#include <Protocol/LoadedImage.h>
#include <Protocol/DevicePath.h>
#include <Guid/FileInfo.h>

//
// Apple "fat" EFI binary (see OpenCorePkg Include/Apple/IndustryStandard/AppleFatBinaryImage.h).
// All header fields are little-endian for the EFI variant (signature 0x0EF1FAB9).
//
#define APPLE_EFI_FAT_SIGNATURE   0x0EF1FAB9
#define MACH_CPU_TYPE_X86_64      0x01000007
#define MAX_FAT_ARCHITECTURES     8

typedef struct {
  INT32   CpuType;
  INT32   CpuSubtype;
  UINT32  Offset;
  UINT32  Size;
  UINT32  Alignment;
} APPLE_FAT_ARCH;

typedef struct {
  UINT32          Signature;
  UINT32          NumberOfFatArch;
  APPLE_FAT_ARCH  FatArch[];
} APPLE_FAT_HEADER;

STATIC EFI_IMAGE_LOAD   mOriginalLoadImage;
STATIC EFI_IMAGE_START  mOriginalStartImage;
STATIC BOOLEAN          mInsideLoadImage;

/**
  Pick the x86_64 slice of an Apple fat EFI binary.

  @param  Buffer    Image buffer.
  @param  Size      Image buffer size.
  @param  Slice     On success the x86_64 slice inside Buffer.
  @param  SliceSize On success the size of the slice.

  @retval EFI_SUCCESS   Buffer is a fat binary and the slice was found.
  @retval EFI_NOT_FOUND Buffer is a fat binary without an x86_64 slice.
  @retval EFI_UNSUPPORTED  Buffer is not a fat binary.
**/
STATIC
EFI_STATUS
AppleFatGetX64Slice (
  IN  VOID   *Buffer,
  IN  UINTN  Size,
  OUT VOID   **Slice,
  OUT UINTN  *SliceSize
  )
{
  APPLE_FAT_HEADER  *Header;
  UINT32            Index;

  if ((Size < sizeof (APPLE_FAT_HEADER)) || (((UINTN)Buffer & (sizeof (UINT32) - 1)) != 0)) {
    return EFI_UNSUPPORTED;
  }

  Header = (APPLE_FAT_HEADER *)Buffer;
  if (Header->Signature != APPLE_EFI_FAT_SIGNATURE) {
    return EFI_UNSUPPORTED;
  }

  if ((Header->NumberOfFatArch == 0) || (Header->NumberOfFatArch > MAX_FAT_ARCHITECTURES)) {
    return EFI_UNSUPPORTED;
  }

  for (Index = 0; Index < Header->NumberOfFatArch; Index++) {
    const APPLE_FAT_ARCH  *Arch;

    Arch = &Header->FatArch[Index];
    if (Arch->CpuType != MACH_CPU_TYPE_X86_64) {
      continue;
    }

    if ((Arch->Offset >= Size) || (Arch->Size > Size - Arch->Offset)) {
      return EFI_UNSUPPORTED;
    }

    *Slice     = (UINT8 *)Buffer + Arch->Offset;
    *SliceSize = Arch->Size;
    return EFI_SUCCESS;
  }

  return EFI_NOT_FOUND;
}

/**
  Read a whole file that is referenced by a file device path.

  @param  DevicePath  A device path ending in a file node on a simple file system.
  @param  FileSize    Size of the file.
  @param  FileData    Allocated buffer with the file content (caller frees).

  @retval EFI_SUCCESS  File read.
**/
STATIC
EFI_STATUS
AppleFatReadFileByPath (
  IN  EFI_DEVICE_PATH_PROTOCOL  *DevicePath,
  OUT UINTN                     *FileSize,
  OUT VOID                      **FileData
  )
{
  EFI_STATUS                       Status;
  EFI_SIMPLE_FILE_SYSTEM_PROTOCOL  *Fs;
  EFI_FILE_PROTOCOL                *Root;
  EFI_FILE_PROTOCOL                *File;
  EFI_FILE_INFO                    *Info;
  UINTN                            InfoSize;

  *FileData = NULL;
  Root      = NULL;
  File      = NULL;

  //
  // The device path is FvFile()/FvVol() for FV images or MediafilePath()/UartPath for
  // the shell; a file path on a volume is what we care about, and LocateDevicePath
  // returns the remaining tail.
  //
  Fs = NULL;
  Status = gBS->LocateDevicePath (
                  &gEfiSimpleFileSystemProtocolGuid,
                  &DevicePath,
                  (VOID **)&Fs
                  );
  if (EFI_ERROR (Status)) {
    return Status;
  }

  //
  // LocateDevicePath modified our local copy; the tail must be a file path.
  //
  if (!IsDevicePathEnd (DevicePath) && (DevicePathType (DevicePath) == MEDIA_DEVICE_PATH) && (DevicePathSubType (DevicePath) == MEDIA_FILEPATH_DP)) {
    Status = Fs->OpenVolume (Fs, &Root);
    if (EFI_ERROR (Status)) {
      return Status;
    }

    Status = Root->Open (
                     Root,
                     &File,
                     ((FILEPATH_DEVICE_PATH *)DevicePath)->PathName,
                     EFI_FILE_MODE_READ,
                     0
                     );
    if (!EFI_ERROR (Status)) {
      InfoSize = 0;
      Status   = File->GetInfo (File, &gEfiFileInfoGuid, &InfoSize, NULL);
      if (Status == EFI_BUFFER_TOO_SMALL) {
        Info = AllocatePool (InfoSize);
        if (Info != NULL) {
          Status = File->GetInfo (File, &gEfiFileInfoGuid, &InfoSize, Info);
          if (!EFI_ERROR (Status)) {
            *FileSize = (UINTN)Info->FileSize;
            *FileData = AllocatePool (*FileSize);
            if (*FileData != NULL) {
              Status = File->Read (File, FileSize, *FileData);
            } else {
              Status = EFI_OUT_OF_RESOURCES;
            }
          }

          FreePool (Info);
        } else {
          Status = EFI_OUT_OF_RESOURCES;
        }
      }

      File->Close (File);
    }

    Root->Close (Root);
  } else {
    Status = EFI_UNSUPPORTED;
  }

  return Status;
}

/**
  gBS->LoadImage wrapper: select the x86_64 slice of Apple fat binaries.

  The slice is passed as a source buffer together with the caller's device
  path, so that the LoadedImage protocol of the new image still refers to the
  file on disk (BdsDxe and boot.efi itself use FilePath for the device handle).
**/
STATIC
EFI_STATUS
EFIAPI
AppleFatLoadImageHook (
  IN  BOOLEAN                   BootPolicy,
  IN  EFI_HANDLE                ParentImageHandle,
  IN  EFI_DEVICE_PATH_PROTOCOL  *DevicePath,
  IN  VOID                      *SourceBuffer OPTIONAL,
  IN  UINTN                     SourceSize,
  OUT EFI_HANDLE                *ImageHandle
  )
{
  EFI_STATUS  Status;
  VOID        *Slice;
  UINTN       SliceSize;
  VOID        *FileData;
  UINTN       FileSize;

  FileData = NULL;
  Slice    = NULL;

  //
  // Never recurse: our own file access does not call LoadImage, but a
  // future change might; the guard keeps the original LoadImage in charge.
  //
  if (mInsideLoadImage) {
    return mOriginalLoadImage (BootPolicy, ParentImageHandle, DevicePath, SourceBuffer, SourceSize, ImageHandle);
  }

  if ((SourceBuffer != NULL) && (SourceSize >= sizeof (UINT32)) &&
      (*(UINT32 *)SourceBuffer == APPLE_EFI_FAT_SIGNATURE))
  {
    Status = AppleFatGetX64Slice (SourceBuffer, SourceSize, &Slice, &SliceSize);
    if (Status == EFI_SUCCESS) {
      DEBUG ((DEBUG_INFO, "[AppleOvmf] LoadImage: fat source buffer -> x86_64 slice %p (%u bytes)\n", Slice, SliceSize));
      return mOriginalLoadImage (BootPolicy, ParentImageHandle, DevicePath, Slice, SliceSize, ImageHandle);
    }

    DEBUG ((DEBUG_WARN, "[AppleOvmf] LoadImage: fat source buffer without x86_64 slice: %r\n", Status));
    return EFI_UNSUPPORTED;
  }

  if ((SourceBuffer == NULL) && (DevicePath != NULL)) {
    Status = AppleFatReadFileByPath (DevicePath, &FileSize, &FileData);
    if (!EFI_ERROR (Status)) {
      Status = AppleFatGetX64Slice (FileData, FileSize, &Slice, &SliceSize);
      if (Status == EFI_SUCCESS) {
        DEBUG ((DEBUG_INFO, "[AppleOvmf] LoadImage: fat file -> x86_64 slice %p (%u bytes)\n", Slice, SliceSize));
        mInsideLoadImage = TRUE;
        Status = mOriginalLoadImage (BootPolicy, ParentImageHandle, DevicePath, Slice, SliceSize, ImageHandle);
        mInsideLoadImage = FALSE;
      } else if (Status == EFI_NOT_FOUND) {
        DEBUG ((DEBUG_WARN, "[AppleOvmf] LoadImage: fat file without x86_64 slice\n"));
      } else {
        //
        // Not a fat binary: hand the device path to the original LoadImage.
        //
        mInsideLoadImage = TRUE;
        Status = mOriginalLoadImage (BootPolicy, ParentImageHandle, DevicePath, NULL, 0, ImageHandle);
        mInsideLoadImage = FALSE;
      }

      FreePool (FileData);
      return Status;
    }
  }

  return mOriginalLoadImage (BootPolicy, ParentImageHandle, DevicePath, SourceBuffer, SourceSize, ImageHandle);
}

/**
  gBS->StartImage wrapper: log every image started and its exit status. This is
  the evidence that Mac OS X's boot.efi was actually started (and, when it
  returns, why it gave up).
**/
STATIC
EFI_STATUS
EFIAPI
AppleFatStartImageHook (
  IN  EFI_HANDLE  ImageHandle,
  OUT UINTN       *ExitDataSize OPTIONAL,
  OUT CHAR16      **ExitData OPTIONAL
  )
{
  EFI_STATUS                 Status;
  EFI_LOADED_IMAGE_PROTOCOL  *LoadedImage;
  CHAR16                     *PathText;

  PathText = NULL;
  LoadedImage = NULL;
  if (!EFI_ERROR (gBS->HandleProtocol (ImageHandle, &gEfiLoadedImageProtocolGuid, (VOID **)&LoadedImage)) &&
      (LoadedImage->FilePath != NULL))
  {
    PathText = ConvertDevicePathToText (LoadedImage->FilePath, TRUE, TRUE);
  }

  DEBUG ((DEBUG_INFO, "[AppleOvmf] StartImage %s\n", PathText != NULL ? PathText : L"<no path>"));
  if (PathText != NULL) {
    FreePool (PathText);
  }

  Status = mOriginalStartImage (ImageHandle, ExitDataSize, ExitData);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_WARN, "[AppleOvmf] StartImage returned %r\n", Status));
  } else {
    DEBUG ((DEBUG_INFO, "[AppleOvmf] StartImage returned %r\n", Status));
  }

  return Status;
}

/**
  Entry point: install the LoadImage/StartImage wrappers.
**/
EFI_STATUS
EFIAPI
FatBinaryDxeEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  if ((gBS->LoadImage == NULL) || (gBS->StartImage == NULL)) {
    return EFI_UNSUPPORTED;
  }

  mOriginalLoadImage  = gBS->LoadImage;
  mOriginalStartImage = gBS->StartImage;
  gBS->LoadImage      = AppleFatLoadImageHook;
  gBS->StartImage     = AppleFatStartImageHook;
  gBS->Hdr.CRC32      = 0;
  gBS->Hdr.CRC32      = CalculateCrc32 ((UINT8 *)gBS, gBS->Hdr.HeaderSize);

  DEBUG ((DEBUG_INFO, "[AppleOvmf] FatBinaryDxe: LoadImage/StartImage hooks installed\n"));
  return EFI_SUCCESS;
}

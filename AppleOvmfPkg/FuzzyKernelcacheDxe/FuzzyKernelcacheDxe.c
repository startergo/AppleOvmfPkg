/** @file
  Fuzzy kernelcache redirection for AppleOvmfPkg.

  OpenCore Kernel.Scheme.FuzzyMatch, in firmware: the EFI_FILE_PROTOCOL.Open of
  every EFI_SIMPLE_FILE_SYSTEM_PROTOCOL the firmware serves (the HFS+ volumes of
  OpenHfsPlus) is hooked so that a READ open of a path containing "\kernelcache"
  that the volume reports as EFI_NOT_FOUND is answered with the newest
  "kernelcache_x86_64*" file in the same directory.

  Reference: OpenCorePkg/Library/OcMainLib/OpenCoreKernel.c, OcKernelFileOpen and
  OcKernelFuzzyMatch, installed with OcVirtualFsLib's EnableVirtualFs.

  Copyright (c) 2026, AppleOvmfPkg contributors. All rights reserved.

  This program and the accompanying materials are licensed and made available
  under the terms and conditions of the BSD License which accompanies this
  distribution.  The full text of the license may be found at
  http://opensource.org/licenses/bsd-license.php

  THE PROGRAM IS DISTRIBUTED UNDER THE BSD LICENSE ON AN "AS IS" BASIS,
  WITHOUT WARRANTIES OR REPRESENTATIONS OF ANY KIND, EITHER EXPRESS OR IMPLIED.

**/

#include <Uefi.h>
#include <Library/UefiLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/BaseOverflowLib.h>
#include <Library/DebugLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PcdLib.h>
#include <Library/OcAppleKernelLib.h>
#include <Library/OcFileLib.h>
#include <Library/OcStringLib.h>
#include <Library/OcVirtualFsLib.h>
#include <Library/UefiBootServicesTableLib.h>

#include <Protocol/SimpleFileSystem.h>
#include <Guid/FileInfo.h>

STATIC CONST CHAR16  mKernelCachePrefix[] = L"kernelcache";

STATIC CONST CHAR16  mKernelCacheName64[]  = L"kernelcache_x86_64";

STATIC
EFI_STATUS
EFIAPI
FuzzyOpen (
  IN  EFI_FILE_PROTOCOL  *This,
  OUT EFI_FILE_PROTOCOL  **NewHandle,
  IN  CHAR16             *FileName,
  IN  UINT64             OpenMode,
  IN  UINT64             Attributes
  );

/**

  Wrap a kernelcache file for boot.efi the way OpenCore's OcKernelFileOpen does
  (OpenCorePkg/Library/OcMainLib/OpenCoreKernel.c): read the file with
  ReadAppleKernel, and when it is an Apple compressed image ("comp" + lzss/lzvn)
  hand boot.efi a virtual file holding the decompressed Mach-O instead of the
  compressed file.  As in OpenCore, the virtual file keeps the name boot.efi
  asked for and the modification time of the real cache file, and owns the
  decompressed buffer (freed on Close).  Every other file (a raw Mach-O, or
  an unreadable one) is returned as the real file.

  On success the caller owns *NewHandle; the decompressed buffer is owned by
  the virtual file and freed on Close.

  @param[in]  CacheFile      The real, open kernelcache file.
  @param[in]  RequestedName  The path boot.efi asked for (kept as the file name).
  @param[out] NewHandle      The handle for boot.efi.

  @retval EFI_SUCCESS            *NewHandle is a hooked real file or a virtual file.
  @retval other                  Error of ReadAppleKernel / CreateVirtualFileFileNameCopy.

**/
STATIC
EFI_STATUS
OpenKernelCache (
  IN  EFI_FILE_PROTOCOL  *CacheFile,
  IN  CONST CHAR16       *RequestedName,
  OUT EFI_FILE_PROTOCOL  **NewHandle
  )
{
  EFI_STATUS  Status;
  BOOLEAN     Is32Bit;
  UINT8       *Kernel;
  UINT32      KernelSize;
  UINT32      AllocatedSize;
  EFI_TIME    ModificationTime;

  //
  // Prefer32Bit = FALSE: the 64-bit kernelcache of a 10.6 x86_64 install.
  // The file position is at 0 here (just opened).
  //
  Kernel        = NULL;
  KernelSize    = 0;
  AllocatedSize = 0;
  Is32Bit       = FALSE;

  Status = ReadAppleKernel (
             CacheFile,
             FALSE,
             &Is32Bit,
             &Kernel,
             &KernelSize,
             &AllocatedSize,
             0,
             NULL
             );
  if (EFI_ERROR (Status)) {
    DEBUG ((
      DEBUG_INFO,
      "fuzzy-kernelcache: ReadAppleKernel failed (%r), using the file as is\n",
      Status
      ));
    return CreateRealFile (CacheFile, FuzzyOpen, TRUE, NewHandle);
  }

  if (Is32Bit) {
    DEBUG ((DEBUG_INFO, "fuzzy-kernelcache: cache is 32-bit, using the file as is\n"));
    FreePool (Kernel);
    return CreateRealFile (CacheFile, FuzzyOpen, TRUE, NewHandle);
  }

  DEBUG ((
    DEBUG_INFO,
    "fuzzy-kernelcache: decompressed kernelcache: %u bytes, Mach-O 0x%08x\n",
    KernelSize,
    *(UINT32 *)Kernel
    ));

  //
  // As OpenCore: the virtual file carries the requested name and the
  // modification time of the real cache file (boot.efi may check either).
  //
  Status = OcGetFileModificationTime (CacheFile, &ModificationTime);
  if (EFI_ERROR (Status)) {
    DEBUG ((
      DEBUG_INFO,
      "fuzzy-kernelcache: OcGetFileModificationTime failed (%r), zero time\n",
      Status
      ));
    ZeroMem (&ModificationTime, sizeof (ModificationTime));
  }

  CacheFile->Close (CacheFile);

  return CreateVirtualFileFileNameCopy (
           (CHAR16 *)RequestedName,
           Kernel,
           KernelSize,
           &ModificationTime,
           NewHandle
           );
}

/**
  EFI_FILE_OPEN callback for OcVirtualFsLib: called for every Open on a volume
  file handle (the volume root and every directory handle opened from it, since
  every successful open returns a hooked handle) with the real (unhooked)
  directory handle.

  The requested name is opened first.  Only when the volume reports
  EFI_NOT_FOUND for a READ open of a kernelcache path is the newest
  kernelcache_x86_64* file in the same directory offered instead; every other
  outcome is the volume's own.

  @param[in]  This        The real directory handle, as passed by VirtualFileOpen.
  @param[out] NewHandle   The file handle of the opened file.
  @param[in]  FileName    The path relative to This.
  @param[in]  OpenMode    The open mode (EFI_FILE_MODE_*).
  @param[in]  Attributes  The file attributes for a create/open.

  @retval EFI_SUCCESS            The file is opened, *NewHandle is a hooked handle.
  @retval EFI_NOT_FOUND          The path is missing and no kernelcache_x86_64* exists.
  @retval other                  The status of the volume's own Open.

**/
STATIC
EFI_STATUS
EFIAPI
FuzzyOpen (
  IN  EFI_FILE_PROTOCOL  *This,
  OUT EFI_FILE_PROTOCOL  **NewHandle,
  IN  CHAR16             *FileName,
  IN  UINT64             OpenMode,
  IN  UINT64             Attributes
  )
{
  EFI_STATUS               Status;
  CHAR16                   *CacheTag;
  EFI_FILE_PROTOCOL        *Directory;
  EFI_FILE_PROTOCOL        *CacheFile;
  CHAR16                   *DirectoryName;
  UINTN                    DirectoryNameLength;
  UINTN                    DirectoryNameSize;
  EFI_FILE_INFO            *FileInfo;
  EFI_FILE_INFO            *FileInfoNext;
  CHAR16                   *CacheName;
  UINTN                    CacheNameLength;
  UINTN                    CacheNameSize;
  EFI_STATUS               SubstStatus;
  DIRECTORY_SEARCH_CONTEXT Context;

  FileInfo = NULL;

  //
  // The volume's own answer first: a cache with the exact name boot.efi asks
  // for is always preferred, and every non-kernelcache open keeps the volume's
  // status (success or error) untouched.
  //
  Status = OcSafeFileOpen (This, NewHandle, FileName, OpenMode, Attributes);
  if (!EFI_ERROR (Status)) {
    //
    // A kernelcache boot.efi opens by its exact name goes through the same
    // decompression as a substituted one, so that a compressed cache built on
    // another install medium is not rejected by boot.efi's identity check.
    //
    CacheTag = OcStriStr (FileName, mKernelCachePrefix);
    if ((CacheTag != NULL) && (CacheTag != FileName) && (CacheTag[-1] == L'\\')) {
      return OpenKernelCache (*NewHandle, FileName, NewHandle);
    }

    //
    // Keep the hook on the handles opened from this directory.
    //
    return CreateRealFile (*NewHandle, FuzzyOpen, TRUE, NewHandle);
  }

  if (  (Status != EFI_NOT_FOUND)
     || (OpenMode != EFI_FILE_MODE_READ)
     || (Attributes != 0)
     || (FileName == NULL))
  {
    return Status;
  }

  CacheTag = OcStriStr (FileName, mKernelCachePrefix);
  if ((CacheTag == NULL) || (CacheTag == FileName) || (CacheTag[-1] != L'\\')) {
    return Status;
  }

  CacheTag--;

  DEBUG ((
    DEBUG_INFO,
    "fuzzy-kernelcache: %s not found, trying newest kernelcache_x86_64*\n",
    FileName
    ));

  //
  // The directory is everything up to and including the backslash before the
  // kernelcache name.
  //
  DirectoryNameLength = (UINTN)(CacheTag - FileName) + 1;
  DirectoryNameSize   = StrnSizeS (FileName, DirectoryNameLength);
  DirectoryName       = AllocateZeroPool (DirectoryNameSize);
  if (DirectoryName == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  CopyMem (DirectoryName, FileName, DirectoryNameSize - sizeof (CHAR16));

  Status = OcSafeFileOpen (This, &Directory, DirectoryName, EFI_FILE_MODE_READ, 0);
  if (EFI_ERROR (Status)) {
    DEBUG ((
      DEBUG_INFO,
      "fuzzy-kernelcache: %s: opening directory %s gave %r\n",
      FileName,
      DirectoryName,
      Status
      ));
    FreePool (DirectoryName);
    return EFI_NOT_FOUND;
  }

  OcDirectorySeachContextInit (&Context);

  for ( ; ; ) {
    SubstStatus = OcGetNewestFileFromDirectory (&Context, Directory, (CHAR16 *)mKernelCacheName64, &FileInfoNext);
    if (EFI_ERROR (SubstStatus)) {
      break;
    }

    if (FileInfo != NULL) {
      FreePool (FileInfo);
    }

    FileInfo = FileInfoNext;

    //
    // Full path = directory (with its trailing backslash) + cache file name,
    // NUL-terminated. Lengths come from an HFS+ name and a path boot.efi passed,
    // so the overflow check is only a guard.
    //
    CacheNameLength = DirectoryNameLength + StrLen (FileInfo->FileName);
    if (  (CacheNameLength < DirectoryNameLength)
       || (CacheNameLength > (MAX_UINTN / sizeof (CHAR16)) - 1))
    {
      SubstStatus = EFI_OUT_OF_RESOURCES;
      break;
    }

    CacheNameSize = (CacheNameLength + 1) * sizeof (CHAR16);

    CacheName = AllocateZeroPool (CacheNameSize);
    if (CacheName == NULL) {
      SubstStatus = EFI_OUT_OF_RESOURCES;
      break;
    }

    SubstStatus = OcUnicodeSafeSPrint (CacheName, CacheNameSize, L"%s%s", DirectoryName, FileInfo->FileName);
    if (EFI_ERROR (SubstStatus)) {
      FreePool (CacheName);
      break;
    }

    SubstStatus = OcSafeFileOpen (This, &CacheFile, CacheName, OpenMode, Attributes);
    DEBUG ((
      DEBUG_INFO,
      "fuzzy-kernelcache: %s -> %s: %r\n",
      FileName,
      CacheName,
      SubstStatus
      ));
    FreePool (CacheName);
    if (EFI_ERROR (SubstStatus)) {
      continue;
    }

    break;
  }

  FreePool (DirectoryName);
  Directory->Close (Directory);
  if (FileInfo != NULL) {
    FreePool (FileInfo);
  }

  if (EFI_ERROR (SubstStatus)) {
    return EFI_NOT_FOUND;
  }

  return OpenKernelCache (CacheFile, FileName, NewHandle);
}

/**

  Entry point: install the file-open hook on every EFI_SIMPLE_FILE_SYSTEM_PROTOCOL.

  @param[in] ImageHandle  The firmware allocated handle for the EFI image.
  @param[in] SystemTable  A pointer to the EFI System Table.

  @retval EFI_SUCCESS      The hook is installed (or the feature is disabled).
  @retval other            Error of EnableVirtualFs.

**/
EFI_STATUS
EFIAPI
FuzzyKernelcacheEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS  Status;

  if (!PcdGetBool (PcdAppleFuzzyKernelcache)) {
    return EFI_SUCCESS;
  }

  Status = EnableVirtualFs (gBS, FuzzyOpen);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_INFO, "fuzzy-kernelcache: EnableVirtualFs failed: %r\n", Status));
    return Status;
  }

  DEBUG ((DEBUG_INFO, "fuzzy-kernelcache: file open hook installed\n"));

  return EFI_SUCCESS;
}

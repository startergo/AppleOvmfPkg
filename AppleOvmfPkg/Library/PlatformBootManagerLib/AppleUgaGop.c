/** @file
  GOP over UGA for UGA-only option ROM drivers (the Mac Edition HD 5870's CypLangur.efi).

  On a real Mac the firmware console drives such a card through UGA: its first UGA SetMode
  programs the display and publishes the card's device properties (ATY,bin_image and
  friends) through DevicePathPropertyDatabase, for boot.efi to hand to the kernel. audk's
  GraphicsConsoleDxe and ConSplitterDxe have no UGA support, so the card would never become
  a console and its SetMode would never run.

  This installs a GOP on every handle that has UGA but no GOP, then connects the handle so
  GraphicsConsole and ConSplitter bind to it. Design follows OpenCorePkg OcConsoleLib
  GopPassThrough.c (OcProvideGopPassThrough), with one difference: GOP SetMode calls the
  UGA's SetMode (OpenCore's returns Success without it), because that call is what makes the
  card's driver light the screen and publish its properties. The framebuffer comes from
  AppleFramebufferInfo (installed by the same driver), read again after each SetMode.

  Copyright (c) 2026, Apple OvmfPkg project
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include "BdsPlatform.h"
#include <Protocol/UgaDraw.h>
#include <Protocol/GraphicsOutput.h>
#include <IndustryStandard/Pci.h>

#define APPLE_FRAMEBUFFER_INFO_PROTOCOL_GUID \
  { 0xE316E100, 0x0751, 0x4C49, { 0x90, 0x56, 0x48, 0x6C, 0x7E, 0x47, 0x29, 0x03 } }

typedef struct APPLE_UGA_FB_INFO APPLE_UGA_FB_INFO;

typedef
EFI_STATUS
(EFIAPI *APPLE_UGA_FB_GET_INFO)(
  IN   APPLE_UGA_FB_INFO     *This,
  OUT  EFI_PHYSICAL_ADDRESS  *FramebufferBase,
  OUT  UINT32                *FramebufferSize,
  OUT  UINT32                *ScreenRowBytes,
  OUT  UINT32                *ScreenWidth,
  OUT  UINT32                *ScreenHeight,
  OUT  UINT32                *ScreenDepth
  );

struct APPLE_UGA_FB_INFO {
  APPLE_UGA_FB_GET_INFO    GetInfo;
};

STATIC EFI_GUID  mAppleUgaGopUgaGuid = EFI_UGA_DRAW_PROTOCOL_GUID;
STATIC EFI_GUID  mAppleUgaGopFbGuid  = APPLE_FRAMEBUFFER_INFO_PROTOCOL_GUID;

typedef struct {
  EFI_UGA_DRAW_PROTOCOL                   *Uga;
  APPLE_UGA_FB_INFO                       *FbInfo;
  EFI_PCI_IO_PROTOCOL                     *PciIo;
  EFI_GRAPHICS_OUTPUT_PROTOCOL            Gop;
  EFI_GRAPHICS_OUTPUT_PROTOCOL_MODE       Mode;
  EFI_GRAPHICS_OUTPUT_MODE_INFORMATION    Info;
} APPLE_UGA_GOP;

/**
  TRUE if the framebuffer the driver reports lies inside one of the device's memory BARs and wholly below
  4 GiB. Mac OS X 10.6 boot args carry the framebuffer base in 32 bits (Boot_Video v_baseAddr), and
  CypLangur.efi builds the base from the low 32 bits of its VRAM BAR: with the BAR above 4 GiB (a 64-bit
  PCI window, -fw_cfg X-PciMmio64Mb) it reported 0x10000, and the 10.6.4 kernel drew its console over
  physical page 0x10000 and reset (2026-12-06). Such a framebuffer is not offered.
**/
STATIC
BOOLEAN
AppleUgaGopFbUsable (
  IN EFI_PCI_IO_PROTOCOL   *PciIo,
  IN EFI_PHYSICAL_ADDRESS  Base,
  IN UINT64                Size
  )
{
  UINT8                              Bar;
  VOID                               *Resources;
  EFI_ACPI_ADDRESS_SPACE_DESCRIPTOR  *Desc;
  BOOLEAN                            Inside;

  if ((PciIo == NULL) || (Size == 0) || (Base + Size > BASE_4GB)) {
    return FALSE;
  }

  Inside = FALSE;
  for (Bar = 0; Bar < PCI_MAX_BAR && !Inside; Bar++) {
    if (EFI_ERROR (PciIo->GetBarAttributes (PciIo, Bar, NULL, &Resources))) {
      continue;
    }

    Desc = Resources;
    if ((Desc->Desc == ACPI_ADDRESS_SPACE_DESCRIPTOR) && (Desc->ResType == ACPI_ADDRESS_SPACE_TYPE_MEM) &&
        (Base >= Desc->AddrRangeMin) && (Base < Desc->AddrRangeMin + Desc->AddrLen))
    {
      Inside = TRUE;
    }

    FreePool (Resources);
  }

  return Inside;
}

//
// The driver's AppleFramebufferInfo, wrapped so that boot.efi (which reads it directly) never gets a
// framebuffer the 10.6 kernel cannot use (see AppleUgaGopFbUsable). One display device is enough here.
//
STATIC APPLE_UGA_FB_GET_INFO  mAppleUgaGopOrigGetInfo;
STATIC EFI_PCI_IO_PROTOCOL    *mAppleUgaGopFbPciIo;

STATIC
EFI_STATUS
EFIAPI
AppleUgaGopGetInfo (
  IN   APPLE_UGA_FB_INFO     *This,
  OUT  EFI_PHYSICAL_ADDRESS  *FramebufferBase,
  OUT  UINT32                *FramebufferSize,
  OUT  UINT32                *ScreenRowBytes,
  OUT  UINT32                *ScreenWidth,
  OUT  UINT32                *ScreenHeight,
  OUT  UINT32                *ScreenDepth
  )
{
  EFI_STATUS  Status;

  Status = mAppleUgaGopOrigGetInfo (This, FramebufferBase, FramebufferSize, ScreenRowBytes, ScreenWidth, ScreenHeight, ScreenDepth);
  if (!EFI_ERROR (Status) &&
      !AppleUgaGopFbUsable (mAppleUgaGopFbPciIo, *FramebufferBase, (UINT64)*ScreenRowBytes * *ScreenHeight))
  {
    DEBUG ((DEBUG_WARN, "[AppleUgaGop] AppleFramebufferInfo base %lx refused (not in the device's BARs below 4 GiB)\n", *FramebufferBase));
    return EFI_UNSUPPORTED;
  }

  return Status;
}

/**
  Fill the GOP mode from the UGA's current mode and the Apple framebuffer info.
**/
STATIC
VOID
AppleUgaGopRefresh (
  IN OUT APPLE_UGA_GOP  *Private
  )
{
  EFI_STATUS            Status;
  UINT32                Width;
  UINT32                Height;
  UINT32                Depth;
  UINT32                Refresh;
  EFI_PHYSICAL_ADDRESS  Base;
  UINT32                Size;
  UINT32                RowBytes;

  if (!EFI_ERROR (Private->Uga->GetMode (Private->Uga, &Width, &Height, &Depth, &Refresh))) {
    Private->Info.HorizontalResolution = Width;
    Private->Info.VerticalResolution   = Height;
    Private->Info.PixelsPerScanLine    = Width;
  }

  Private->Info.PixelFormat  = PixelBltOnly;
  Private->Mode.FrameBufferBase = 0;
  Private->Mode.FrameBufferSize = 0;
  if (Private->FbInfo != NULL) {
    Status = Private->FbInfo->GetInfo (Private->FbInfo, &Base, &Size, &RowBytes, &Width, &Height, &Depth);
    if (!EFI_ERROR (Status) && (Base != 0) && (RowBytes != 0) &&
        !AppleUgaGopFbUsable (Private->PciIo, Base, (UINT64)RowBytes * Height))
    {
      DEBUG ((DEBUG_WARN, "[AppleUgaGop] framebuffer %lx is not inside the device's BARs below 4 GiB: draw-only GOP\n", Base));
      Status = EFI_UNSUPPORTED;
    }

    if (!EFI_ERROR (Status) && (Base != 0) && (RowBytes != 0)) {
      //
      // 32 bpp, little-endian 0x00RRGGBB, as the Mac kernel's boot console expects.
      //
      Private->Info.PixelFormat       = PixelBlueGreenRedReserved8BitPerColor;
      Private->Info.PixelsPerScanLine = RowBytes / sizeof (UINT32);
      Private->Mode.FrameBufferBase   = Base;
      Private->Mode.FrameBufferSize   = Size;
    }

    DEBUG ((
      DEBUG_INFO,
      "[AppleUgaGop] AppleFramebufferInfo: %r base %lx size %x rowbytes %u %ux%ux%u\n",
      Status,
      Base,
      Size,
      RowBytes,
      Width,
      Height,
      Depth
      ));
  }
}

STATIC
EFI_STATUS
EFIAPI
AppleUgaGopQueryMode (
  IN  EFI_GRAPHICS_OUTPUT_PROTOCOL          *This,
  IN  UINT32                                ModeNumber,
  OUT UINTN                                 *SizeOfInfo,
  OUT EFI_GRAPHICS_OUTPUT_MODE_INFORMATION  **Info
  )
{
  if ((ModeNumber != 0) || (SizeOfInfo == NULL) || (Info == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  *Info = AllocateCopyPool (This->Mode->SizeOfInfo, This->Mode->Info);
  if (*Info == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  *SizeOfInfo = This->Mode->SizeOfInfo;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
AppleUgaGopSetMode (
  IN EFI_GRAPHICS_OUTPUT_PROTOCOL  *This,
  IN UINT32                        ModeNumber
  )
{
  APPLE_UGA_GOP  *Private;
  EFI_STATUS     Status;

  if (ModeNumber != 0) {
    return EFI_UNSUPPORTED;
  }

  Private = BASE_CR (This, APPLE_UGA_GOP, Gop);
  Status  = Private->Uga->SetMode (
                            Private->Uga,
                            Private->Info.HorizontalResolution,
                            Private->Info.VerticalResolution,
                            32,
                            60
                            );
  DEBUG ((
    DEBUG_INFO,
    "[AppleUgaGop] UGA SetMode %ux%ux32: %r\n",
    Private->Info.HorizontalResolution,
    Private->Info.VerticalResolution,
    Status
    ));
  if (!EFI_ERROR (Status)) {
    AppleUgaGopRefresh (Private);
  }

  return Status;
}

STATIC
EFI_STATUS
EFIAPI
AppleUgaGopBlt (
  IN EFI_GRAPHICS_OUTPUT_PROTOCOL       *This,
  IN EFI_GRAPHICS_OUTPUT_BLT_PIXEL      *BltBuffer OPTIONAL,
  IN EFI_GRAPHICS_OUTPUT_BLT_OPERATION  BltOperation,
  IN UINTN                              SourceX,
  IN UINTN                              SourceY,
  IN UINTN                              DestinationX,
  IN UINTN                              DestinationY,
  IN UINTN                              Width,
  IN UINTN                              Height,
  IN UINTN                              Delta OPTIONAL
  )
{
  APPLE_UGA_GOP  *Private;

  Private = BASE_CR (This, APPLE_UGA_GOP, Gop);
  //
  // EFI_GRAPHICS_OUTPUT_BLT_PIXEL and EFI_UGA_PIXEL share their layout, and the
  // operations are numbered alike (VideoFill, VideoToBltBuffer, BufferToVideo, VideoToVideo).
  //
  return Private->Uga->Blt (
                         Private->Uga,
                         (EFI_UGA_PIXEL *)BltBuffer,
                         (EFI_UGA_BLT_OPERATION)BltOperation,
                         SourceX,
                         SourceY,
                         DestinationX,
                         DestinationY,
                         Width,
                         Height,
                         Delta
                         );
}

/**
  Install a GOP on every UGA-only handle and connect it, so the console uses the card.
**/
VOID
AppleProvideGopOverUga (
  VOID
  )
{
  EFI_STATUS                    Status;
  UINTN                         Count;
  EFI_HANDLE                    *Handles;
  UINTN                         Index;
  EFI_UGA_DRAW_PROTOCOL         *Uga;
  EFI_GRAPHICS_OUTPUT_PROTOCOL  *Gop;
  APPLE_UGA_GOP                 *Private;
  UINT32                        Width;
  UINT32                        Height;
  UINT32                        Depth;
  UINT32                        Refresh;

  Status = gBS->LocateHandleBuffer (ByProtocol, &mAppleUgaGopUgaGuid, NULL, &Count, &Handles);
  if (EFI_ERROR (Status)) {
    return;
  }

  for (Index = 0; Index < Count; Index++) {
    if (EFI_ERROR (gBS->HandleProtocol (Handles[Index], &mAppleUgaGopUgaGuid, (VOID **)&Uga)) ||
        !EFI_ERROR (gBS->HandleProtocol (Handles[Index], &gEfiGraphicsOutputProtocolGuid, (VOID **)&Gop)))
    {
      continue;
    }

    if (EFI_ERROR (Uga->GetMode (Uga, &Width, &Height, &Depth, &Refresh))) {
      DEBUG ((DEBUG_INFO, "[AppleUgaGop] handle %p: UGA GetMode failed, skipped\n", Handles[Index]));
      continue;
    }

    Private = AllocateZeroPool (sizeof (*Private));
    if (Private == NULL) {
      break;
    }

    Private->Uga = Uga;
    if (EFI_ERROR (gBS->HandleProtocol (Handles[Index], &gEfiPciIoProtocolGuid, (VOID **)&Private->PciIo))) {
      Private->PciIo = NULL;
    }

    if (EFI_ERROR (gBS->HandleProtocol (Handles[Index], &mAppleUgaGopFbGuid, (VOID **)&Private->FbInfo)) &&
        EFI_ERROR (gBS->LocateProtocol (&mAppleUgaGopFbGuid, NULL, (VOID **)&Private->FbInfo)))
    {
      Private->FbInfo = NULL;
    }

    if ((Private->FbInfo != NULL) && (mAppleUgaGopOrigGetInfo == NULL)) {
      mAppleUgaGopOrigGetInfo   = Private->FbInfo->GetInfo;
      mAppleUgaGopFbPciIo       = Private->PciIo;
      Private->FbInfo->GetInfo  = AppleUgaGopGetInfo;
    }

    Private->Gop.QueryMode                = AppleUgaGopQueryMode;
    Private->Gop.SetMode                  = AppleUgaGopSetMode;
    Private->Gop.Blt                      = AppleUgaGopBlt;
    Private->Gop.Mode                     = &Private->Mode;
    Private->Mode.MaxMode                 = 1;
    Private->Mode.Mode                    = 0;
    Private->Mode.Info                    = &Private->Info;
    Private->Mode.SizeOfInfo              = sizeof (Private->Info);
    Private->Info.HorizontalResolution    = Width;
    Private->Info.VerticalResolution      = Height;
    AppleUgaGopRefresh (Private);

    Status = gBS->InstallMultipleProtocolInterfaces (&Handles[Index], &gEfiGraphicsOutputProtocolGuid, &Private->Gop, NULL);
    DEBUG ((
      DEBUG_INFO,
      "[AppleUgaGop] GOP over UGA on handle %p %s (%ux%u, AppleFramebufferInfo %a): %r\n",
      Handles[Index],
      DevicePathFromHandle (Handles[Index]) != NULL ? ConvertDevicePathToText (DevicePathFromHandle (Handles[Index]), FALSE, FALSE) : L"(no device path)",
      Width,
      Height,
      (Private->FbInfo != NULL) ? "yes" : "no",
      Status
      ));
    if (EFI_ERROR (Status)) {
      FreePool (Private);
      continue;
    }

    //
    // Set the mode now, as a real Mac's firmware does at power-on: GraphicsConsole only calls
    // SetMode when the mode it picks differs from the current one, and mode 0 is both.
    //
    Private->Gop.SetMode (&Private->Gop, 0);

    //
    // Bind GraphicsConsole (and through it ConSplitter) to the new GOP.
    //
    Status = gBS->ConnectController (Handles[Index], NULL, NULL, TRUE);
    DEBUG ((DEBUG_INFO, "[AppleUgaGop] reconnect: %r, text output on the handle: %a\n", Status,
      EFI_ERROR (gBS->HandleProtocol (Handles[Index], &gEfiSimpleTextOutProtocolGuid, (VOID **)&Gop)) ? "no" : "yes"));
  }

  FreePool (Handles);
}

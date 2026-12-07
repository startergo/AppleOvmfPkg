/** @file
  Apple console environment for Mac OS X boot.efi (10.6.x):
  - EFI_CONSOLE_CONTROL_PROTOCOL on gST->ConsoleOutHandle (boot.efi refuses to run without it).
  - A GOP on gST->ConsoleOutHandle (boot.efi locates GOP via the console handle).
  Implementation follows OpenCorePkg Library/OcConsoleLib (OcProvideConsoleGop +
  OcConsoleControlInstallProtocol), simplified: one mode variable, no renderer.

  Copyright (c) AppleOvmfPkg authors. BSD-2-Clause-Patent.
**/

#include "BdsPlatform.h"
#include <Protocol/ConsoleControl.h>

STATIC EFI_CONSOLE_CONTROL_SCREEN_MODE  mAppleConsoleMode     = EfiConsoleControlScreenText;
STATIC BOOLEAN                          mAppleConsoleIsSetup  = FALSE;
STATIC EFI_GRAPHICS_OUTPUT_PROTOCOL     *mAppleConsoleGop     = NULL;
STATIC EFI_HANDLE_PROTOCOL              mAppleOriginalHandleProtocol;

/**
  gBS->HandleProtocol replacement: gST->ConsoleOutHandle always answers GOP (OpenCore
  ConsoleGop.c ConsoleHandleProtocol). Every other query goes to the original.
**/
STATIC
EFI_STATUS
EFIAPI
AppleConsoleHandleProtocol (
  IN  EFI_HANDLE  Handle,
  IN  EFI_GUID    *Protocol,
  OUT VOID        **Interface
  )
{
  if ((Handle == gST->ConsoleOutHandle) &&
      (Protocol != NULL) &&
      CompareGuid (Protocol, &gEfiGraphicsOutputProtocolGuid) &&
      (mAppleConsoleGop != NULL))
  {
    *Interface = mAppleConsoleGop;
    return EFI_SUCCESS;
  }

  return mAppleOriginalHandleProtocol (Handle, Protocol, Interface);
}

/**

  @retval EFI_SUCCESS  Mode information returned.
**/
STATIC
EFI_STATUS
EFIAPI
AppleConsoleControlGetMode (
  IN  EFI_CONSOLE_CONTROL_PROTOCOL     *This,
  OUT EFI_CONSOLE_CONTROL_SCREEN_MODE  *Mode,
  OUT BOOLEAN                          *GopUgaExists OPTIONAL,
  OUT BOOLEAN                          *StdInLocked OPTIONAL
  )
{
  if (Mode != NULL) {
    *Mode = mAppleConsoleMode;
  }

  if (GopUgaExists != NULL) {
    *GopUgaExists = (mAppleConsoleGop != NULL);
  }

  if (StdInLocked != NULL) {
    *StdInLocked = FALSE;
  }

  return EFI_SUCCESS;
}

/**
  Graphics mode hides the text cursor and homes it (OC semantics); text mode is a no-op here
  as we never paint over the firmware text console.
**/
STATIC
EFI_STATUS
EFIAPI
AppleConsoleControlSetMode (
  IN EFI_CONSOLE_CONTROL_PROTOCOL     *This,
  IN EFI_CONSOLE_CONTROL_SCREEN_MODE  Mode
  )
{
  if (Mode >= EfiConsoleControlScreenMaxValue) {
    return EFI_INVALID_PARAMETER;
  }

  if ((Mode == EfiConsoleControlScreenGraphics) && (gST->ConOut != NULL)) {
    gST->ConOut->EnableCursor (gST->ConOut, FALSE);
    gST->ConOut->SetCursorPosition (gST->ConOut, 0, 0);
  }

  mAppleConsoleMode = Mode;
  DEBUG ((DEBUG_INFO, "[AppleConsole] SetMode %d\n", (INT32)Mode));
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
AppleConsoleControlLockStdIn (
  IN EFI_CONSOLE_CONTROL_PROTOCOL  *This,
  IN CHAR16                        *Password
  )
{
  //
  // No keyboard lock support: this is what the Intel reference implementation does
  // when the console splitter does not provide one.
  //
  return EFI_SUCCESS;
}

STATIC EFI_CONSOLE_CONTROL_PROTOCOL  mAppleConsoleControl = {
  AppleConsoleControlGetMode,
  AppleConsoleControlSetMode,
  AppleConsoleControlLockStdIn
};

/**

  @retval EFI_SUCCESS          Environment is ready.
  @retval EFI_UNSUPPORTED      No GOP in the system (boot.efi needs one).
**/
EFI_STATUS
AppleConsoleSetup (
  VOID
  )
{
  EFI_STATUS                    Status;
  EFI_CONSOLE_CONTROL_PROTOCOL  *ConsoleControl;

  if (mAppleConsoleIsSetup) {
    return EFI_SUCCESS;
  }

  if (gST->ConsoleOutHandle == NULL) {
    return EFI_NOT_READY;
  }

  //
  // 1. Make sure gST->ConsoleOutHandle carries a GOP (OpenCore OcProvideConsoleGop).
  //
  mAppleConsoleGop = NULL;
  Status           = gBS->HandleProtocol (gST->ConsoleOutHandle, &gEfiGraphicsOutputProtocolGuid, (VOID **)&mAppleConsoleGop);
  if (EFI_ERROR (Status)) {
    mAppleConsoleGop = NULL;
    Status           = gBS->LocateProtocol (&gEfiGraphicsOutputProtocolGuid, NULL, (VOID **)&mAppleConsoleGop);
    if (!EFI_ERROR (Status)) {
      Status = gBS->InstallMultipleProtocolInterfaces (
                      &gST->ConsoleOutHandle,
                      &gEfiGraphicsOutputProtocolGuid,
                      mAppleConsoleGop,
                      NULL
                      );
      DEBUG ((DEBUG_INFO, "[AppleConsole] GOP %p installed on ConsoleOutHandle: %r\n", mAppleConsoleGop, Status));
    }
  } else {
    DEBUG ((DEBUG_INFO, "[AppleConsole] GOP %p already on ConsoleOutHandle\n", mAppleConsoleGop));
  }

  if (EFI_ERROR (Status) || (mAppleConsoleGop == NULL)) {
    mAppleConsoleGop = NULL;
  }

  //
  // 2. Route HandleProtocol so the console handle keeps answering GOP even if a driver
  //    (e.g. ConSplitter) re-creates the handle (OpenCore ConsoleGop.c, Route=TRUE).
  //
  mAppleOriginalHandleProtocol = gBS->HandleProtocol;
  if (mAppleOriginalHandleProtocol != AppleConsoleHandleProtocol) {
    gBS->HandleProtocol = AppleConsoleHandleProtocol;
    gBS->Hdr.CRC32      = 0;
    gBS->CalculateCrc32 (gBS, gBS->Hdr.HeaderSize, &gBS->Hdr.CRC32);
  }

  //
  // 3. EFI_CONSOLE_CONTROL_PROTOCOL on the console handle (OpenCore OcConsoleControlInstallProtocol).
  //
  ConsoleControl = NULL;
  Status         = gBS->HandleProtocol (gST->ConsoleOutHandle, &gEfiConsoleControlProtocolGuid, (VOID **)&ConsoleControl);
  if (!EFI_ERROR (Status) && (ConsoleControl != NULL)) {
    CopyMem (ConsoleControl, &mAppleConsoleControl, sizeof (*ConsoleControl));
  } else {
    Status = gBS->InstallMultipleProtocolInterfaces (
                    &gST->ConsoleOutHandle,
                    &gEfiConsoleControlProtocolGuid,
                    &mAppleConsoleControl,
                    NULL
                    );
    DEBUG ((DEBUG_INFO, "[AppleConsole] ConsoleControl installed: %r\n", Status));
  }

  mAppleConsoleIsSetup = TRUE;
  return (mAppleConsoleGop != NULL) ? EFI_SUCCESS : EFI_UNSUPPORTED;
}

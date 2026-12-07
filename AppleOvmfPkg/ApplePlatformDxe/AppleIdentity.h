/** @file
  The virtual Mac identity AppleOvmfPkg gives a guest by default.

  Like VMware Fusion, which gives every macOS guest its own (virtual)
  identity unless told to reflect the host, AppleOvmfPkg does not
  pretend to be a particular physical Mac.  The guest is what it is: a
  QEMU "Q35" machine, presented as the virtual Mac model "QEMU1,1".

  Every name that makes up this default identity lives in this one
  header, so nothing about it is hidden in code.  None of these values
  belongs to a real machine.  They are all replaced, each one
  independently, when the user passes an override (QEMU -smbios or
  fw_cfg, see ApplePlatformDxe.c and README.md).

  Copyright (c) 2024, AppleOvmfPkg contributors
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#ifndef APPLE_IDENTITY_H_
#define APPLE_IDENTITY_H_

#include <Uefi.h>

//
// SMBIOS type 0 vendor and type 1 / 2 / 3 manufacturer.
//
#define APPLE_IDENTITY_VENDOR   "QEMU"
#define APPLE_IDENTITY_APPLE_VENDOR "Apple Inc."

//
// The model name (SMBIOS type 1 product, DataHub SystemProductName) and
// the board-id (SMBIOS type 2 product, NVRAM HW_BID).  The board-id of a
// real Mac is a 12-character code; QEMU's virtual platform is named in
// plain words so it can never be mistaken for one.
//
// Default model (2026-12-04): MacPro5,1 must be the IORegistry model
// identifier, so the default takes the MacPro5,1 profile from OcMacInfoLib
// (board-id Mac-F221BEC8, SMC data, firmware features).  Serial, MLB,
// ROM and system UUID stay virtual (derived from the UUID); vendor
// "Apple Inc." and the model's Boot ROM version (144.0.0.0.0).  The
// old virtual vendor "QEMU" and "AOVMF1.00" are unused by default.
// The previous virtual model "QEMU1,1" / board-id "QEMU Q35 Virtual
// Platform" (AppleSetVirtualProfile) is no longer the default.
//
#define APPLE_IDENTITY_MODEL    "MacPro5,1"
#define APPLE_IDENTITY_BOARD_ID "Mac-F221BEC8"

//
// Firmware version strings (SMBIOS type 0).  The date is appended by
// ApplePlatformDxe at run time.
//
#define APPLE_IDENTITY_BIOS_VERSION  "AOVMF1.00"

//
// The default system serial number is derived from the system UUID: a
// fixed prefix followed by base-36 digits of the UUID, so two guests
// with different UUIDs (QEMU -uuid) never share a serial.
//
#define APPLE_IDENTITY_SERIAL_PREFIX "QM"
#define APPLE_IDENTITY_SERIAL_DIGITS 10
#define APPLE_IDENTITY_MLB_DIGITS    17

//
// System UUID used when QEMU was not given -uuid (QEMU then writes an
// all-zero UUID to the SMBIOS table and nothing is known about the
// guest).  It is a made-up value: the ASCII letters "QEMU" "AOVM" in
// the first two fields mark it as this firmware's own placeholder.
//
#define APPLE_IDENTITY_PLACEHOLDER_UUID { 0x51554D55, 0x414F, 0x564D, { 0x46, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01 } }

//
// SMC revision and version (SMBIOS type 134, DataHub SmcRevision /
// SmcBranch / SmcPlatform): what QEMU's isa-applesmc reports (REV key
// = 1.13f), so the OS sees one consistent SMC version.
//
#define APPLE_IDENTITY_SMC_REVISION { 0x01, 0x13, 0x0f, 0x00, 0x00, 0x03 }

#endif /* APPLE_IDENTITY_H_ */

/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026-present Open Handheld Collective
 *   https://github.com/OpenHandheldCollective
 */

/**
  Quirks - live patches for bugs in XBL's drivers, the storage protocol the
  early copy of the menu leaves installed for the ABL, and an override that
  makes XBL's security checks accept every image.
*/

#ifndef __EFI_QUIRKS_H__
#define __EFI_QUIRKS_H__

#include "Base/OablBase.h"

#include "Efi/Efi.h"

#include <Protocol/OpenAblMenuHost.h>

#include "Efi/Serial.h"

// XBL's SdccDxe asks every SD card for 1.8 V signalling (S18R in ACMD41)
// but never sends CMD11, so UHS cards that wait for it are never found.
// Clears S18R at every ACMD41 site in firmware code outside this image (at
// most 16), and on the chips with SOC_QUIRK_SD_XPC (SM8250, SM8550, SM8650
// and SM8750) sets XPC there too. With S18R clear, the builds that would
// then ask a card for the slot's UHS speed ask for high speed instead. Every
// build gives a card one second to power up; that becomes four seconds for
// the rest of the boot, so a card put in or swapped at the menu gets them
// too. Then signals card detection again. On SM4450 a card that detection
// leaves holding DAT low is power-cycled and detected again. If the card still
// can't be read, tries the driver's own speed choice (some cards only work at
// the default speed), and Auto CMD12 instead of CMD23 for cards older than SD
// 3.0. The SM4450, SM6450 and G2 Gen 2 SdccDxe builds (Core/Soc's SOC_SDCC)
// get more words patched, and the G2 Gen 2 also gets its SD command line
// pull-up. With Diagnostics the SD slot is logged before and after. Returns
// the number of S18R sites patched.
UINT32
QuirksSdccUhs (
  IN UINT32   Chip,
  IN BOOLEAN  Diagnostics,
  IN LOG_SINK Log
);

// Signals XBL's SD card detection event group
// (b7972c36-8a4c-4a56-8b02-1159b52d4bfb).
VOID
QuirksSignalSdDetect (VOID);

// The SM8250's PartitionDxe "repairs" a card's GPT, and overwrites an MBR
// card's MBR, when it binds it. Retargets two branches so it declines
// instead, in every loaded image that has them (XBL's own image holds
// dormant copies). Only on chips with SOC_QUIRK_GPT_CLOBBER (SM8250), once a
// boot. Call it right before the first connect: patching or even scanning at
// the ABL's start bootloops.
VOID
QuirksGptClobber (
  IN UINT32   Chip,
  IN LOG_SINK Log
);

// The SM8250's FAT driver gives a volume more FAT-cache groups than its tag
// array holds, overflowing into the data cache. Caps each mounted volume's
// FAT-cache group mask to the data cache's, when the layout is the known
// one. Only on chips with SOC_QUIRK_FAT_CACHE (SM8250).
VOID
QuirksFatCache (
  IN UINT32   Chip,
  IN LOG_SINK Log
);

// Connects every controller, with the GPT quirk before, and an image in
// userdata and the FAT quirk after.
VOID
QuirksConnectAll (
  IN UINT32   Chip,
  IN LOG_SINK Log
);

// Gets storage ready to read: signals SD card detection, retries a card that
// can't be read as QuirksSdccUhs does, then QuirksConnectAll.
VOID
QuirksPrepareStorage (
  IN UINT32   Chip,
  IN LOG_SINK Log
);

// Returns ChipInfo's chip id, or 0 if it can't be read.
UINT32
QuirksChipId (VOID);

// Sets the entry point Run calls. Call before QuirksInstallProtocol.
VOID
QuirksSetRun (IN OPENABL_STORAGE_RUN Run);

// Writes "openabl-menu: " and Line to the ABL's logger. Does nothing if Log is
// NULL.
VOID
QuirksToAbl (
  IN OPENABL_STORAGE_LOG Log OPTIONAL,
  IN CONST CHAR8        *Line
);

// Returns a LOG_SINK that writes through QuirksToAbl to Log, which may be
// NULL.
LOG_SINK
QuirksAblLog (IN OPENABL_STORAGE_LOG Log OPTIONAL);

// Installs the ABL's storage protocol (OPENABL_STORAGE_PROTOCOL) on a new
// handle for the rest of boot services, so the menu must stay loaded. Chip
// is kept for the calls.
EFI_STATUS
QuirksInstallProtocol (IN UINT32 Chip);

// XBL's SecurityStubDxe has edk2's Defer3rdPartyImageLoad, which refuses
// images from a drive until EndOfDxe, so the EFI images the menu boots
// would be refused. Replaces the Security and Security2 checks with ones
// that accept every image, once a boot. The menu's own load (from a buffer)
// passes the stock check, so this waits until the menu knows it stays
// loaded, as the new checks are its own functions. Logs one line.
VOID
SecurityAcceptAll (IN LOG_SINK Log);

#endif

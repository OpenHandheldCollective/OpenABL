/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026-present Open Handheld Collective
 *   https://github.com/OpenHandheldCollective
 */

/**
  RtVars - EFI variables the OS can use after ExitBootServices.

  XBL's variable services return EFI_UNSUPPORTED at runtime, so OpenABL
  replaces them with its own driver, VarRt, just before a boot. The OS saves
  its changes to a file on the ESP, like EBBR's file-backed store and
  U-Boot. The next boot writes them into XBL's store, see Core/VarStore.h.
*/

#ifndef __EFI_RT_VARS_H__
#define __EFI_RT_VARS_H__

#include "Base/OablBase.h"

#include "Efi/Efi.h"
#include "Efi/Serial.h"

// Pages the driver needs, a multiple of 64 KiB, or 0 if its embedded image is
// damaged.
UINTN
RtVarsPages (VOID);

// Starts the driver in Size bytes at Base, which the caller allocated outside
// the carveouts and made executable, and swaps its services into the runtime
// table. Only works once. On failure XBL's services stay and the caller frees
// the memory.
EFI_STATUS
RtVarsInstall (
  IN EFI_PHYSICAL_ADDRESS Base,
  IN UINTN                Size,
  IN LOG_SINK             Log
);

// TRUE once RtVarsInstall has succeeded.
BOOLEAN
RtVarsInstalled (VOID);

// Creates the file on Fs if it's missing, as the OS only copies VarToFile to
// an existing file. Does nothing unless the driver is installed.
VOID
RtVarsFileEnsure (
  IN EFI_HANDLE Fs OPTIONAL,
  IN LOG_SINK   Log
);

// Writes the OS's saved changes into XBL's store, skipping what VarFileAllowed
// doesn't list. The file must be on Volumes with the Id and Generation
// published last boot. The Generation then goes up so the file is applied
// once. Call it before anything reads those variables. It looks again on
// each call until it finds a file, as a USB drive may come up late.
VOID
RtVarsApply (
  IN CONST EFI_HANDLE *Volumes,
  IN UINTN             Count,
  IN LOG_SINK          Log
);

#endif

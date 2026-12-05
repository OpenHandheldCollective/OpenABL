/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026-present Open Handheld Collective
 *   https://github.com/OpenHandheldCollective
 */

/**
  FwUpdate - installs an ABL image staged in \openabl\update\ by Linux.
*/

#ifndef __EFI_FW_UPDATE_H__
#define __EFI_FW_UPDATE_H__

#include "Base/OablBase.h"

#include "Efi/Efi.h"

#include "Efi/MenuHost.h"
#include "Efi/Serial.h"

#define FW_UPDATE_DIR "\\openabl\\update"

typedef enum {
  FW_UPDATE_NONE,
  // Refused, already installed, or the write failed.
  FW_UPDATE_NOT_WRITTEN,
  // Restart to run it.
  FW_UPDATE_WRITTEN,
} FW_UPDATE_OUTCOME;

typedef enum {
  // Just before the ABL is written. Version is the one being installed.
  FW_UPDATE_SCREEN_INSTALLING,
  // Written to every slot; the device restarts into it next.
  FW_UPDATE_SCREEN_DONE,
  // Refused or not written. The staged files are gone, so the user has to
  // copy them again to retry.
  FW_UPDATE_SCREEN_FAILED,
} FW_UPDATE_SCREEN;

// Tells the user what the update is doing. Version is the staged image's,
// empty if unknown. For FW_UPDATE_SCREEN_FAILED, Status is why (an ESRT
// status from Core/FwUpdate.h) and Why the details, in English.
typedef VOID (*FW_UPDATE_SHOW) (
  IN FW_UPDATE_SCREEN Screen,
  IN CONST CHAR8     *Version,
  IN UINT32           Status,
  IN CONST CHAR8     *Why,
  IN VOID            *Context
);

// Storage must be ready and settings loaded.
FW_UPDATE_OUTCOME
FwUpdateRun (
  IN CONST MENU_HOST     *Host,
  IN EFI_HANDLE          *Volumes,
  IN UINTN                Count,
  IN FW_UPDATE_SHOW       Show OPTIONAL,
  IN VOID                *Context,
  IN LOG_SINK             Log
);

#endif

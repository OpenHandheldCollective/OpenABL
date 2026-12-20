/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026-present Open Handheld Collective
 *   https://github.com/OpenHandheldCollective
 */

/**
  DefaultFiles - boots the removable-media default file.

  A drive is searched for \EFI\BOOT\BOOTAA64.EFI or BOOTARM.EFI, once, as
  part of the shared boot scan (BootEntriesScan). The image is loaded by
  device path, or from a raw FAT32 read when XBL's FAT driver can't find or
  load it.
*/

#ifndef __EFI_DEFAULT_FILES_H__
#define __EFI_DEFAULT_FILES_H__

#include "Base/OablBase.h"

#include "Efi/Efi.h"
#include "Efi/Serial.h"

extern CONST CHAR8 *CONST gDefaultFilesPaths[2];

// A drive's default file, as DefaultFilesFind finds it.
typedef struct _DEFAULT_FILE {
  // One of gDefaultFilesPaths, or NULL if the drive has none.
  CONST CHAR8 *Path;
  // XBL's FAT driver doesn't see it: it is read straight off FAT32.
  BOOLEAN Raw;
} DEFAULT_FILE;

// Finds Fs's default file, through the file system first, then straight
// off FAT32. Returns FALSE, with Out->Path NULL, if Fs has none.
BOOLEAN
DefaultFilesFind (
  IN EFI_HANDLE     Fs,
  OUT DEFAULT_FILE *Out
);

// Loads File, which DefaultFilesFind found on Fs, into *Image, by device
// path or straight off FAT32 when XBL's FAT driver can't, logging to Log.
// Returns FALSE if it won't load.
BOOLEAN
DefaultFilesLoad (
  IN EFI_HANDLE          Fs,
  IN CONST DEFAULT_FILE *File,
  IN LOG_SINK            Log,
  OUT EFI_HANDLE        *Image
);

// Callbacks from DefaultFilesBoot. Each is passed Ctx.
typedef struct _DEFAULT_FILES_HOST {
  // Called just before the image from Fs starts.
  VOID (*BeforeStart) (
    IN VOID      *Ctx,
    IN EFI_HANDLE Fs
  );
  // Called when the started image returns.
  VOID (*AfterReturn) (IN VOID *Ctx);
  VOID (*Log) (
    IN VOID        *Ctx,
    IN CONST CHAR8 *Line
  );
  VOID *Ctx;
} DEFAULT_FILES_HOST;

typedef enum {
  // It didn't load.
  DEFAULT_FILES_OUTCOME_NOT_FOUND,
  // It started. *Returned has its exit status.
  DEFAULT_FILES_OUTCOME_RETURNED,
} DEFAULT_FILES_OUTCOME;

// Boots File, which DefaultFilesFind found on Fs. An image that returns an
// error is unloaded.
DEFAULT_FILES_OUTCOME
DefaultFilesBoot (
  IN EFI_HANDLE                Fs,
  IN CONST DEFAULT_FILE       *File,
  IN CONST DEFAULT_FILES_HOST *Host,
  OUT EFI_STATUS              *Returned OPTIONAL
);

#endif

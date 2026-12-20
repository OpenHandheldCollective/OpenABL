/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026-present Open Handheld Collective
 *   https://github.com/OpenHandheldCollective
 */

/**
  DefaultFiles - boots the removable-media default file.
*/

#include "Efi/DefaultFiles.h"

#include "Base/OablBase.h"

#include "Base/Memory.h"
#include "Base/Buffer.h"
#include "Base/Print.h"
#include "Core/EfiData.h"
#include "Efi/Files.h"
#include "Efi/Efi.h"

CONST CHAR8 *CONST gDefaultFilesPaths[2] = {"\\EFI\\BOOT\\BOOTAA64.EFI",
                                            "\\EFI\\BOOT\\BOOTARM.EFI"};

#define PATHS (sizeof (gDefaultFilesPaths) / sizeof (*gDefaultFilesPaths))

#define SAY(Log, ...) LogPrint ((Log), "default file: " __VA_ARGS__)

#define STATUS_STR(Status) StatusText ((Status), (CHAR8[STATUS_TEXT_SIZE]){0})

STATIC BOOLEAN
ReadRaw (
  IN EFI_HANDLE    Fs,
  IN CONST CHAR8  *Path,
  OUT OABL_BUFFER *Out
)
{
  return RawFatReadRange (Fs, Path, 0, MAX_UINTN, Out);
}

// Loads the image from DevicePath, or from Buffer if given. BootPolicy is
// FALSE, so the path must match the file.
STATIC EFI_STATUS
Load (
  IN CONST UINT8       *DevicePath,
  IN CONST OABL_BUFFER *Buffer OPTIONAL,
  OUT EFI_HANDLE       *Image
)
{
  EFI_DEVICE_PATH_PROTOCOL *Path = (EFI_DEVICE_PATH_PROTOCOL *)DevicePath;

  *Image = NULL;
  if (Buffer) {
    return gBS->LoadImage (
      FALSE, gImageHandle, Path, Buffer->Data, Buffer->Len, Image
    );
  }
  return gBS->LoadImage (FALSE, gImageHandle, Path, NULL, 0, Image);
}

CONST CHAR8 *
DefaultFilesFind (IN EFI_HANDLE Fs)
{
  OABL_BUFFER Probe = {0};
  BOOLEAN     Found;

  for (UINTN Index = 0; Index < PATHS; Index++) {
    if (FilesExists (Fs, gDefaultFilesPaths[Index])) {
      return gDefaultFilesPaths[Index];
    }
  }
  // One byte shows the file is there without reading it all.
  for (UINTN Index = 0; Index < PATHS; Index++) {
    Found = RawFatReadRange (Fs, gDefaultFilesPaths[Index], 0, 1, &Probe);
    BufferFree (&Probe);
    if (Found) {
      return gDefaultFilesPaths[Index];
    }
  }
  return NULL;
}

BOOLEAN
DefaultFilesLoad (
  IN EFI_HANDLE     Fs,
  IN LOG_SINK       Log,
  OUT EFI_HANDLE   *Image,
  OUT CONST CHAR8 **Path OPTIONAL
)
{
  OABL_BUFFER  Buffer     = {0};
  OABL_BUFFER  DrivePath  = {0};
  OABL_BUFFER  FileNode   = {0};
  OABL_BUFFER  FullPath   = {0};
  BOOLEAN      HaveBuffer = FALSE;
  BOOLEAN      Loaded     = FALSE;
  CONST CHAR8 *Found      = NULL;
  EFI_STATUS   Status;

  *Image = NULL;
  if (Path) {
    *Path = NULL;
  }
  // Look through the file system first, then read FAT32 directly.
  for (UINTN Index = 0; Index < PATHS && !Found; Index++) {
    if (FilesExists (Fs, gDefaultFilesPaths[Index])) {
      Found = gDefaultFilesPaths[Index];
    }
  }
  if (!Found) {
    for (UINTN Index = 0; Index < PATHS && !Found; Index++) {
      if (ReadRaw (Fs, gDefaultFilesPaths[Index], &Buffer)) {
        Found      = gDefaultFilesPaths[Index];
        HaveBuffer = TRUE;
      }
    }
    if (!Found) {
      return FALSE;
    }
    SAY (Log, "%s readable only straight off FAT32", Found);
  }
  if (!PathsHandlePath (Fs, &DrivePath) ||
      !UefiFilePathNode (Found, &FileNode) ||
      !UefiJoin (
        (OABL_BYTES[]){BufferBytes (&DrivePath), BufferBytes (&FileNode)}, 2,
        &FullPath
      )) {
    goto Done;
  }
  SAY (Log, "loading %s", Found);
  Status = Load (FullPath.Data, HaveBuffer ? &Buffer : NULL, Image);
  if (Status != EFI_SUCCESS) {
    // XBL's FAT driver, or the earlier raw copy, failed. Read it again
    // straight off FAT32.
    SAY (
      Log, "LoadImage failed (%s): trying straight off FAT32",
      STATUS_STR (Status)
    );
    BufferFree (&Buffer);
    HaveBuffer = ReadRaw (Fs, Found, &Buffer);
    if (!HaveBuffer || Load (FullPath.Data, &Buffer, Image) != EFI_SUCCESS) {
      SAY (Log, "no luck straight off FAT32 either");
      goto Done;
    }
  }
  Loaded = TRUE;
  if (Path) {
    *Path = Found;
  }
Done:
  BufferFree (&Buffer);
  BufferFree (&DrivePath);
  BufferFree (&FileNode);
  BufferFree (&FullPath);
  return Loaded;
}

DEFAULT_FILES_OUTCOME
DefaultFilesBoot (
  IN CONST EFI_HANDLE         *Drives,
  IN UINTN                     Count,
  IN CONST DEFAULT_FILES_HOST *Host,
  OUT EFI_STATUS              *Returned OPTIONAL
)
{
  LOG_SINK Log = {Host->Log, Host->Ctx};

  for (UINTN Index = 0; Index < Count; Index++) {
    EFI_HANDLE   Fs = Drives[Index];
    EFI_HANDLE   Image;
    CONST CHAR8 *Path;
    EFI_STATUS   Status;

    if (!DefaultFilesLoad (Fs, Log, &Image, &Path)) {
      continue;
    }
    Host->BeforeStart (Host->Ctx, Fs);
    Status = StartImageFreeExitData (Image);
    Host->AfterReturn (Host->Ctx);
    if (EFI_ERROR (Status)) {
      (VOID)gBS->UnloadImage (Image);
    }
    SAY (Log, "%s returned: %s", Path, STATUS_STR (Status));
    if (Returned) {
      *Returned = Status;
    }
    return DEFAULT_FILES_OUTCOME_RETURNED;
  }
  return DEFAULT_FILES_OUTCOME_NOT_FOUND;
}

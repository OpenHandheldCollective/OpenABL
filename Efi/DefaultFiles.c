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

BOOLEAN
DefaultFilesFind (
  IN EFI_HANDLE     Fs,
  OUT DEFAULT_FILE *Out
)
{
  OABL_BUFFER Probe = {0};
  BOOLEAN     Found;

  *Out = (DEFAULT_FILE){0};
  for (UINTN Index = 0; Index < PATHS; Index++) {
    if (FilesExists (Fs, gDefaultFilesPaths[Index])) {
      Out->Path = gDefaultFilesPaths[Index];
      return TRUE;
    }
  }
  // One byte shows the file is there without reading it all.
  for (UINTN Index = 0; Index < PATHS; Index++) {
    Found = RawFatReadRange (Fs, gDefaultFilesPaths[Index], 0, 1, &Probe);
    BufferFree (&Probe);
    if (Found) {
      *Out = (DEFAULT_FILE){.Path = gDefaultFilesPaths[Index], .Raw = TRUE};
      return TRUE;
    }
  }
  return FALSE;
}

BOOLEAN
DefaultFilesLoad (
  IN EFI_HANDLE          Fs,
  IN CONST DEFAULT_FILE *File,
  IN LOG_SINK            Log,
  OUT EFI_HANDLE        *Image
)
{
  OABL_BUFFER Buffer     = {0};
  OABL_BUFFER DrivePath  = {0};
  OABL_BUFFER FileNode   = {0};
  OABL_BUFFER FullPath   = {0};
  BOOLEAN     HaveBuffer = FALSE;
  BOOLEAN     Loaded     = FALSE;
  EFI_STATUS  Status;

  *Image = NULL;
  if (!File->Path) {
    return FALSE;
  }
  if (File->Raw) {
    if (!ReadRaw (Fs, File->Path, &Buffer)) {
      SAY (Log, "%s won't read straight off FAT32", File->Path);
      return FALSE;
    }
    HaveBuffer = TRUE;
    SAY (Log, "%s readable only straight off FAT32", File->Path);
  }
  if (!PathsHandlePath (Fs, &DrivePath) ||
      !UefiFilePathNode (File->Path, &FileNode) ||
      !UefiJoin (
        (OABL_BYTES[]){BufferBytes (&DrivePath), BufferBytes (&FileNode)}, 2,
        &FullPath
      )) {
    goto Done;
  }
  SAY (Log, "loading %s", File->Path);
  Status = Load (FullPath.Data, HaveBuffer ? &Buffer : NULL, Image);
  if (Status != EFI_SUCCESS) {
    // XBL's FAT driver, or the earlier raw copy, failed. Read it again
    // straight off FAT32.
    SAY (
      Log, "LoadImage failed (%s): trying straight off FAT32",
      STATUS_STR (Status)
    );
    BufferFree (&Buffer);
    HaveBuffer = ReadRaw (Fs, File->Path, &Buffer);
    if (!HaveBuffer || Load (FullPath.Data, &Buffer, Image) != EFI_SUCCESS) {
      SAY (Log, "no luck straight off FAT32 either");
      goto Done;
    }
  }
  Loaded = TRUE;
Done:
  BufferFree (&Buffer);
  BufferFree (&DrivePath);
  BufferFree (&FileNode);
  BufferFree (&FullPath);
  return Loaded;
}

DEFAULT_FILES_OUTCOME
DefaultFilesBoot (
  IN EFI_HANDLE                Fs,
  IN CONST DEFAULT_FILE       *File,
  IN CONST DEFAULT_FILES_HOST *Host,
  OUT EFI_STATUS              *Returned OPTIONAL
)
{
  LOG_SINK   Log = {Host->Log, Host->Ctx};
  EFI_HANDLE Image;
  EFI_STATUS Status;

  if (!DefaultFilesLoad (Fs, File, Log, &Image)) {
    return DEFAULT_FILES_OUTCOME_NOT_FOUND;
  }
  Host->BeforeStart (Host->Ctx, Fs);
  Status = StartImageFreeExitData (Image);
  Host->AfterReturn (Host->Ctx);
  if (EFI_ERROR (Status)) {
    (VOID)gBS->UnloadImage (Image);
  }
  SAY (Log, "%s returned: %s", File->Path, STATUS_STR (Status));
  if (Returned) {
    *Returned = Status;
  }
  return DEFAULT_FILES_OUTCOME_RETURNED;
}

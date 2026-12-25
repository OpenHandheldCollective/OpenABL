/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026-present Open Handheld Collective
 *   https://github.com/OpenHandheldCollective
 */

#include "Efi/RtVars.h"

#include <Protocol/Rng.h>

#include "Base/Buffer.h"
#include "Base/Memory.h"
#include "Base/Print.h"
#include "Base/Text.h"
#include "Core/EfiData.h"
#include "Core/Settings.h"
#include "Core/VarStore.h"
#include "Efi/Files.h"
#include "VarRt/VarRtSetup.h"

// The driver, flattened by Scripts/flatpe.py.
extern CONST UINT8 gOablAssetVarRt[];
extern CONST UINTN gOablAssetVarRtSize;

#define STATUS_STR(Status) StatusText ((Status), (CHAR8[STATUS_TEXT_SIZE]){0})


STATIC EFI_GUID mRngGuid = EFI_RNG_PROTOCOL_GUID;

// The file's Id and Generation for this boot. Id 0 is none.
STATIC BOOLEAN mStateRead;
STATIC UINT64  mId;
STATIC UINT32  mGeneration;
STATIC BOOLEAN mInstalled;

// splitmix64's finaliser.
STATIC UINT64
Mix (IN UINT64 Value)
{
  Value ^= Value >> 30;
  Value *= 0xbf58476d1ce4e5b9ull;
  Value ^= Value >> 27;
  Value *= 0x94d049bb133111ebull;
  return Value ^ (Value >> 31);
}

// From the RNG if XBL has one, else the clock. It only has to tell this
// device's files from others'.
STATIC UINT64
NewId (VOID)
{
  EFI_RNG_PROTOCOL *Rng = LocateProtocol (&mRngGuid);
  UINT64            Id  = 0;
  EFI_TIME          Time;

  if (Rng && Rng->GetRNG (Rng, NULL, sizeof (Id), (UINT8 *)&Id) == EFI_SUCCESS &&
      Id) {
    return Id;
  }
  ZeroMem (&Time, sizeof (Time));
  gRT->GetTime (&Time, NULL);
  Id = Mix (
    ClockNowUs () ^ (UINT64)Time.Nanosecond << 20 ^ (UINT64)Time.Second << 52 ^
    (UINT64)Time.Minute << 46 ^ (UINT64)Time.Day << 40 ^ (UINT64)(UINTN)&Time
  );
  return Id ? Id : 1;
}

STATIC EFI_STATUS
SaveState (VOID)
{
  UINT8 Bytes[12];

  WriteLe64 (Bytes, mId);
  WriteLe32 (Bytes + 8, mGeneration);
  return SettingsFlagSet (SETTINGS_FLAG_VAR_FILE, Bytes, sizeof (Bytes));
}

// Reads the Id and Generation from misc, making them the first time.
STATIC VOID
State (IN LOG_SINK Log)
{
  OABL_BUFFER Flag = {0};
  EFI_STATUS  Status;

  if (mStateRead) {
    return;
  }
  mStateRead = TRUE;
  if (SettingsFlagGet (SETTINGS_FLAG_VAR_FILE, &Flag) && Flag.Len == 12) {
    mId         = ReadLe64 (Flag.Data);
    mGeneration = ReadLe32 (Flag.Data + 8);
  }
  BufferFree (&Flag);
  if (mId) {
    return;
  }
  mId         = NewId ();
  mGeneration = 1;
  Status      = SaveState ();
  LogPrint (
    Log, "variables: new file id %016llx%s", mId,
    EFI_ERROR (Status) ? " (misc can't keep it: what the OS changes won't be "
                         "applied at the next boot)"
                       : ""
  );
}

// Name as ASCII for the log, '?' for the rest.
STATIC VOID
NameText (
  IN CONST VAR_RECORD *Record,
  OUT CHAR8           *Out,
  IN UINTN             Size
)
{
  UINTN Index = 0;

  for (; Index + 1 < Size && 2 * Index + 1 < Record->NameSize; Index++) {
    UINT16 C = (UINT16)(Record->Name[2 * Index] |
                        Record->Name[2 * Index + 1] << 8);

    if (!C) {
      break;
    }
    Out[Index] = C >= 0x20 && C < 0x7F ? (CHAR8)C : '?';
  }
  Out[Index] = 0;
}

// Applies a checked file's records and returns how many it had. *Applied
// grows by how many went into the store.
STATIC UINTN
ApplyFile (
  IN CONST UINT8         *Bytes,
  IN CONST VAR_FILE_INFO *Info,
  IN LOG_SINK             Log,
  IN OUT UINTN           *Applied
)
{
  UINTN      Offset = VAR_FILE_HEADER_SIZE;
  UINTN      Count  = 0;
  VAR_RECORD Record;

  while (VarFileNext (Bytes, Info, &Offset, &Record)) {
    BOOLEAN    Delete = (Record.Flags & VAR_FLAG_DELETED) != 0;
    CHAR8      Name[64];
    EFI_STATUS Status;

    Count++;
    NameText (&Record, Name, sizeof (Name));
    if (!VarFileAllowed (&Record)) {
      LogPrint (
        Log, "variables: %s not applied: not one OpenABL takes from the OS",
        Name
      );
      continue;
    }
    // Records are 8-byte aligned in the file's buffer, so the name and GUID
    // are aligned too.
    if (Delete) {
      Status = gRT->SetVariable (
        (CHAR16 *)Record.Name, (EFI_GUID *)Record.Guid, 0, 0, NULL
      );
      if (Status == EFI_NOT_FOUND) {
        Status = EFI_SUCCESS;
      }
    } else {
      Status = gRT->SetVariable (
        (CHAR16 *)Record.Name, (EFI_GUID *)Record.Guid, Record.Attributes,
        Record.DataSize, (VOID *)Record.Data
      );
    }
    LogPrint (
      Log, "variables: %s %s: %s", Delete ? "deleted" : "set", Name,
      STATUS_STR (Status)
    );
    if (!EFI_ERROR (Status)) {
      (*Applied)++;
    }
  }
  return Count;
}

// TRUE the first time a file with this checksum is reported, so repeated
// RtVarsApply calls don't log it again.
STATIC BOOLEAN
FirstTold (IN CONST OABL_BUFFER *File)
{
  STATIC UINT32 Told[8];
  STATIC UINTN  Count;
  UINT32        Crc = File->Len >= 16 ? ReadLe32 (File->Data + 12) : 0;

  for (UINTN Index = 0; Index < Count; Index++) {
    if (Told[Index] == Crc) {
      return FALSE;
    }
  }
  if (Count < sizeof (Told) / sizeof (*Told)) {
    Told[Count++] = Crc;
  }
  return TRUE;
}

VOID
RtVarsApply (
  IN CONST EFI_HANDLE *Volumes,
  IN UINTN             Count,
  IN LOG_SINK          Log
)
{
  STATIC BOOLEAN Done;
  BOOLEAN        Found   = FALSE;
  UINTN          Read    = 0;
  UINTN          Applied = 0;
  EFI_STATUS     Status;

  if (Done) {
    return;
  }
  State (Log);
  for (UINTN Index = 0; Index < Count; Index++) {
    OABL_BUFFER   File = {0};
    VAR_FILE_INFO Info;

    if (!FilesRead (Volumes[Index], VAR_FILE_PATH, VAR_FILE_LIMIT, &File)) {
      continue;
    }
    if (!VarFileCheck (File.Data, File.Len, &Info)) {
      if (FirstTold (&File)) {
        LogLine (Log, "variables: " VAR_FILE_NAME " is damaged: ignored");
      }
    } else if (!mId || Info.Id != mId || Info.Generation != mGeneration) {
      if (Info.Count && FirstTold (&File)) {
        LogPrint (
          Log,
          "variables: " VAR_FILE_NAME " is from another boot (id %016llx "
          "generation %u; now %016llx generation %u): %u change(s) ignored",
          Info.Id, Info.Generation, mId, mGeneration, Info.Count
        );
      }
    } else {
      Found = TRUE;
      Read += ApplyFile (File.Data, &Info, Log, &Applied);
    }
    BufferFree (&File);
  }
  // No file yet. A USB drive may come up later, so look again next call.
  Done = Found;
  if (!Read) {
    return;
  }
  // The file is used up even if some records failed, so it's never applied
  // twice.
  mGeneration++;
  Status = SaveState ();
  LogPrint (
    Log,
    "variables: %u of %u change(s) from the OS applied; file generation "
    "now %u%s",
    (UINT32)Applied, (UINT32)Read, mGeneration,
    EFI_ERROR (Status) ? " (misc couldn't keep it)" : ""
  );
}

UINTN
RtVarsPages (VOID)
{
  if (gOablAssetVarRtSize < sizeof (VAR_RT_IMAGE_HEADER) ||
      CompareMem (gOablAssetVarRt, VAR_RT_IMAGE_MAGIC, 8) != 0) {
    return 0;
  }
  return AlignUp (ReadLe32 (gOablAssetVarRt + 12), SIZE_64KB) / EFI_PAGE_SIZE;
}

// Cleans the data cache and invalidates the instruction cache, so the copied
// code can be fetched.
STATIC VOID
CodeSync (
  IN UINT8 *Base,
  IN UINTN  Size
)
{
#if defined(__aarch64__)
  UINT64 Ctr;
  UINT64 Start = (UINT64)(UINTN)Base;
  UINT64 End   = Start + Size;
  UINT64 DLine;
  UINT64 ILine;

  __asm__ volatile ("mrs %0, ctr_el0" : "=r"(Ctr));
  DLine = 4ull << ((Ctr >> 16) & 0xF);
  ILine = 4ull << (Ctr & 0xF);
  for (UINT64 At = Start & ~(DLine - 1); At < End; At += DLine) {
    __asm__ volatile ("dc cvau, %0" ::"r"(At) : "memory");
  }
  __asm__ volatile ("dsb ish" ::: "memory");
  for (UINT64 At = Start & ~(ILine - 1); At < End; At += ILine) {
    __asm__ volatile ("ic ivau, %0" ::"r"(At) : "memory");
  }
  __asm__ volatile ("dsb ish\n\tisb" ::: "memory");
#else
  (VOID)Base;
  (VOID)Size;
#endif
}

EFI_STATUS
RtVarsInstall (
  IN EFI_PHYSICAL_ADDRESS Base,
  IN UINTN                Size,
  IN LOG_SINK             Log
)
{
  UINT8       *At = (UINT8 *)(UINTN)Base;
  UINTN        Body;
  UINT32       Entry;
  UINT32       ImageSize;
  VAR_RT_SETUP Setup;
  EFI_STATUS   Status;

  if (mInstalled) {
    return EFI_ALREADY_STARTED;
  }
  if (!RtVarsPages ()) {
    return EFI_LOAD_ERROR;
  }
  Body      = gOablAssetVarRtSize - sizeof (VAR_RT_IMAGE_HEADER);
  Entry     = ReadLe32 (gOablAssetVarRt + 8);
  ImageSize = ReadLe32 (gOablAssetVarRt + 12);
  if (ImageSize > Size || Body > ImageSize || Entry >= Body) {
    return EFI_LOAD_ERROR;
  }
  State (Log);
  CopyMem (At, gOablAssetVarRt + sizeof (VAR_RT_IMAGE_HEADER), Body);
  ZeroMem (At + Body, Size - Body);
  CodeSync (At, Body);
  ZeroMem (&Setup, sizeof (Setup));
  Setup.Version         = VAR_RT_SETUP_VERSION;
  Setup.BootServices    = gBS;
  Setup.RuntimeServices = gRT;
  Setup.FileId          = mId;
  Setup.FileGeneration  = mGeneration;
  Status                = ((VAR_RT_ENTRY)(UINTN)(At + Entry))(&Setup);
  if (EFI_ERROR (Status)) {
    CHAR8 Line[160];

    SPrint (
      Line, sizeof (Line),
      "variables: the runtime driver didn't start (%s after %u name(s) from "
      "XBL, %u variable(s) copied): the OS gets XBL's services",
      STATUS_STR (Status), Setup.Names, Setup.Variables
    );
    LogLine (Log, Line);
    // For the OS, which never sees this log. Volatile, under the file's GUID
    // so the driver never copies it.
    gRT->SetVariable (
      VAR_START_ERROR_NAME, (EFI_GUID *)gVarFileGuid,
      EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS,
      AsciiStrLen (Line), Line
    );
    return Status;
  }
  gRT->GetVariable         = Setup.GetVariable;
  gRT->GetNextVariableName = Setup.GetNextVariableName;
  gRT->SetVariable         = Setup.SetVariable;
  gRT->QueryVariableInfo   = Setup.QueryVariableInfo;
  UefiTableHeaderCrc ((UINT8 *)gRT);
  mInstalled = TRUE;
  LogPrint (
    Log,
    "variables: runtime driver at 0x%llx: %u variable(s) for the OS (%llu of "
    "%llu KiB, %u unreadable), up to %llu bytes each; changes go to "
    VAR_FILE_NAME " (generation %u)",
    (UINT64)Base, Setup.Variables, Setup.StoreUsed / 1024,
    Setup.StoreSize / 1024, Setup.Unreadable, Setup.MaxVariableSize,
    mGeneration
  );
  return EFI_SUCCESS;
}

BOOLEAN
RtVarsInstalled (VOID)
{
  return mInstalled;
}

VOID
RtVarsFileEnsure (
  IN EFI_HANDLE Fs OPTIONAL,
  IN LOG_SINK   Log
)
{
  UINT8      Header[VAR_FILE_HEADER_SIZE];
  VAR_STORE  None = {NULL, 0, 0};
  EFI_STATUS Status;

  if (!mInstalled || !Fs || FilesExists (Fs, VAR_FILE_PATH)) {
    return;
  }
  VarFileWrite (&None, mId, mGeneration, Header);
  Status = FilesWrite (Fs, VAR_FILE_PATH, Header, sizeof (Header));
  LogPrint (
    Log,
    "variables: " VAR_FILE_NAME " made on the boot drive, for the OS to save "
    "its changes to: %s",
    STATUS_STR (Status)
  );
}

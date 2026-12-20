/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026-present Open Handheld Collective
 *   https://github.com/OpenHandheldCollective
 */

/**
  BootEntries - finds what each filesystem offers to boot.
*/

#include "Boot/BootEntries.h"

#include "Base/Memory.h"
#include "Base/Print.h"
#include "Core/Bls.h"
#include "Core/EfiData.h"
#include "Core/Pe.h"
#include "Base/Buffer.h"
#include "Efi/DefaultFiles.h"
#include "Efi/Files.h"
#include "Efi/Serial.h"

// Size limit for entry files and loader.conf.
#define TEXT_LIMIT ((UINTN)64 << 10)

CONST CHAR8 *
BootEntriesVolumeKind (IN CONST BOOT_ENTRIES_VOLUME *V)
{
  return V->Removable ? "removable drive" : "internal drive";
}

CHAR8 *
BootEntriesVolumeDescribe (IN CONST BOOT_ENTRIES_VOLUME *V)
{
  return SPrintAlloc ("%s (%s)", V->Name, BootEntriesVolumeKind (V));
}

VOID
BootEntriesVolumeFree (IN OUT BOOT_ENTRIES_VOLUME *V)
{
  BufferFree (&V->Dev);
  FreePool (V->Name);
  FreePool (V->PartUuid);
  FreePool (V->LoaderDefault);
  FreePool (V->PartName);
  BootEntryListFree (&V->Entries);
  *V = (BOOT_ENTRIES_VOLUME){0};
}

VOID
BootEntriesVolumesFree (IN OUT BOOT_ENTRIES_VOLUMES *Volumes)
{
  for (UINTN Index = 0; Index < Volumes->Count; Index++) {
    BootEntriesVolumeFree (&Volumes->Items[Index]);
  }
  VecFree (Volumes);
}

STATIC BOOLEAN
Removable (IN EFI_HANDLE Fs)
{
  // Never open BlockIo exclusively. That would disconnect the filesystem
  // above it.
  EFI_BLOCK_IO_PROTOCOL *BlockIo = GetProtocol (Fs, &gEfiBlockIoProtocolGuid);

  return BlockIo && BlockIo->Media && BlockIo->Media->RemovableMedia;
}

// Returns the GPT partition GUID from the path's HD() node, in systemd's
// uppercase format, or NULL.
STATIC CHAR8 *
PartUuid (IN CONST OABL_BUFFER *Dev)
{
  UEFI_NODE    Node;
  UEFI_NODE    Hd;
  OABL_BYTES   Data;
  CONST UINT8 *Guid;
  BOOLEAN      Found = FALSE;
  UINTN        At    = 0;

  while (UefiNextNode (Dev->Data, Dev->Len, &At, &Node)) {
    if (Node.Type == UEFI_TYPE_MEDIA && Node.SubType == UEFI_MEDIA_HARD_DRIVE) {
      Hd    = Node;
      Found = TRUE;
    }
  }
  if (!Found) {
    return NULL;
  }
  Data = UefiNodeData (&Hd);
  // PartitionNumber(4) Start(8) Size(8) Signature(16) MBRType(1)
  // SignatureType(1)
  if (Data.Len < 38 || Data.Ptr[37] != 0x02) {
    return NULL;
  }
  Guid = Data.Ptr + 20;
  return SPrintAlloc (
    "%08X-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X", (UINT32)ReadLe32 (Guid),
    (UINT32)ReadLe16 (Guid + 4), (UINT32)ReadLe16 (Guid + 6), Guid[8], Guid[9],
    Guid[10], Guid[11], Guid[12], Guid[13], Guid[14], Guid[15]
  );
}

// Moves Entry into Out. Frees it if out of memory.
STATIC VOID
PushEntry (
  IN OUT BOOT_ENTRY_LIST *Out,
  IN OUT BOOT_ENTRY      *Entry
)
{
  if (!VecPush (Out, *Entry)) {
    BootEntryFree (Entry);
  }
}

STATIC VOID
Type1Entries (
  IN EFI_HANDLE           Fs,
  IN OUT BOOT_ENTRY_LIST *Out
)
{
  FILES_DIR_ENTRIES List = {0};

  FilesList (Fs, BLS_ENTRIES_DIR, &List);
  for (UINTN Index = 0; Index < List.Count; Index++) {
    CONST CHAR8 *Name = List.Items[Index].Name;
    BOOT_ENTRY   Entry;
    CHAR8       *Path;
    CHAR8       *Text;

    if (List.Items[Index].IsDir ||
        !TextEndsWithNoCase (TextOf (Name), ".conf")) {
      continue;
    }
    Path = SPrintAlloc ("%s\\%s", BLS_ENTRIES_DIR, Name);
    if (!Path) {
      continue;
    }
    Text = FilesReadText (Fs, Path, TEXT_LIMIT);
    if (Text) {
      if (BlsType1Entry (Name, TextOf (Text), BLS_ARCH, &Entry)) {
        PushEntry (Out, &Entry);
      } else {
        SerialLog (
          "  %s: skipped (other architecture, or nothing to start)", Path
        );
      }
    }
    FreePool (Text);
    FreePool (Path);
  }
  FilesEntriesFree (&List);
}

// Reads a UKI's section Name as text, up to TEXT_LIMIT bytes. Returns NULL
// if there is no such section.
STATIC CHAR8 *
Section (
  IN EFI_HANDLE         Fs,
  IN CONST CHAR8       *Path,
  IN CONST PE_SECTIONS *Sections,
  IN CONST CHAR8       *Name
)
{
  CONST PE_SECTION *Found = PeFind (Sections->Items, Sections->Count, Name);
  OABL_BUFFER       Data;
  UINT64            Offset;
  UINTN             Len;
  CHAR8            *Text;

  if (!Found) {
    return NULL;
  }
  PeSectionDataRange (Found, &Offset, &Len);
  if (!FilesReadPart (
        Fs, Path, Offset, Len < TEXT_LIMIT ? Len : TEXT_LIMIT, &Data
      )) {
    return NULL;
  }
  Text = Utf8Lossy (Data.Data, Data.Len);
  BufferFree (&Data);
  return Text;
}

STATIC VOID
UkiEntries (
  IN EFI_HANDLE           Fs,
  IN OUT BOOT_ENTRY_LIST *Out
)
{
  FILES_DIR_ENTRIES List = {0};

  FilesList (Fs, BLS_UKI_DIR, &List);
  for (UINTN Index = 0; Index < List.Count; Index++) {
    CONST CHAR8 *Name     = List.Items[Index].Name;
    PE_SECTIONS  Sections = {0};
    BOOT_ENTRY   Entry;
    CONST CHAR8 *Why;
    CHAR8       *Path;
    CHAR8       *Osrel;
    CHAR8       *Uname;

    if (List.Items[Index].IsDir ||
        !TextEndsWithNoCase (TextOf (Name), ".efi")) {
      continue;
    }
    Path = SPrintAlloc ("%s\\%s", BLS_UKI_DIR, Name);
    if (!Path) {
      continue;
    }
    if (!FilesReadPeSections (Fs, Path, &Sections, &Why)) {
      SerialLog ("  %s: %s; skipped", Path, Why);
    } else if (!PeFind (Sections.Items, Sections.Count, ".linux")) {
      SerialLog ("  %s: no .linux section, not a UKI; skipped", Path);
    } else {
      Osrel = Section (Fs, Path, &Sections, ".osrel");
      Uname = Section (Fs, Path, &Sections, ".uname");
      if (BlsUkiEntry (
            Name, TextOf (Osrel ? Osrel : ""),
            Uname ? TextOf (Uname) : (OABL_TEXT){NULL, 0}, &Entry
          )) {
        PushEntry (Out, &Entry);
      }
      FreePool (Osrel);
      FreePool (Uname);
    }
    VecFree (&Sections);
    FreePool (Path);
  }
  FilesEntriesFree (&List);
}

// Lists everything bootable on V's filesystem into V->Entries, in boot
// order, and reads loader.conf's default pattern and timeout, once.
STATIC VOID
Scan (IN OUT BOOT_ENTRIES_VOLUME *V)
{
  BOOT_ENTRY_LIST *Out = &V->Entries;
  CHAR8           *Conf;
  UINTN            Default;

  Type1Entries (V->Fs, Out);
  UkiEntries (V->Fs, Out);
  BlsSort (Out->Items, Out->Count);
  Conf = FilesReadText (V->Fs, BLS_LOADER_CONF, TEXT_LIMIT);
  if (Conf) {
    V->LoaderDefault = BlsLoaderConfDefault (TextOf (Conf));
    V->HasTimeout    = BlsLoaderConfTimeout (
      TextOf (Conf), &V->TimeoutMenu, &V->TimeoutSeconds
    );
  }
  if (BlsPickDefault (Out->Items, Out->Count, V->LoaderDefault, &Default)) {
    // Move the default to the front, keeping the others in order.
    BOOT_ENTRY Entry = Out->Items[Default];

    for (UINTN Index = Default; Index > 0; Index--) {
      Out->Items[Index] = Out->Items[Index - 1];
    }
    Out->Items[0] = Entry;
  }
  FreePool (Conf);
}

STATIC BOOLEAN
RemovableFirst (
  IN CONST VOID *A,
  IN CONST VOID *B,
  IN VOID       *Context
)
{
  (VOID)Context;
  return ((CONST BOOT_ENTRIES_VOLUME *)A)->Removable &&
         !((CONST BOOT_ENTRIES_VOLUME *)B)->Removable;
}

// Gets Fs's media id. Returns FALSE if it has no BlockIo or no media.
STATIC BOOLEAN
MediaIdOf (
  IN EFI_HANDLE Fs,
  OUT UINT32   *Id
)
{
  // Never open BlockIo exclusively. That would disconnect the filesystem
  // above it.
  EFI_BLOCK_IO_PROTOCOL *BlockIo = GetProtocol (Fs, &gEfiBlockIoProtocolGuid);

  *Id = 0;
  if (!BlockIo || !BlockIo->Media || !BlockIo->Media->MediaPresent) {
    return FALSE;
  }
  *Id = BlockIo->Media->MediaId;
  return TRUE;
}

// Scans drive Fs, the Index'th asked for, into *Out. Returns FALSE if it
// has no device path.
STATIC BOOLEAN
ScanDrive (
  IN EFI_HANDLE            Fs,
  IN UINTN                 Index,
  OUT BOOT_ENTRIES_VOLUME *Out
)
{
  BOOT_ENTRIES_VOLUME V = {.Fs = Fs};

  *Out = (BOOT_ENTRIES_VOLUME){0};
  if (!PathsHandlePath (Fs, &V.Dev)) {
    return FALSE;
  }
  V.HasMediaId = MediaIdOf (Fs, &V.MediaId);
  Scan (&V);
  DefaultFilesFind (Fs, &V.DefaultFile);
  V.Name = FilesVolumeLabel (Fs);
  if (!V.Name) {
    V.Name = SPrintAlloc ("drive %zu", Index);
  }
  V.PartUuid  = PartUuid (&V.Dev);
  V.PartName  = FilesPartitionName (Fs);
  V.Removable = Removable (Fs);
  SerialLog (
    "volume %s (%s): %zu entr%s%s", V.Name, BootEntriesVolumeKind (&V),
    V.Entries.Count, V.Entries.Count == 1 ? "y" : "ies",
    V.DefaultFile.Path ? ", default file" : ""
  );
  for (UINTN Index2 = 0; Index2 < V.Entries.Count; Index2++) {
    CONST BOOT_ENTRY *Entry = &V.Entries.Items[Index2];
    CHAR8             Counter[64];

    BlsCounterDebug (
      Entry->HasCounter, Entry->Counter, Counter, sizeof (Counter)
    );
    SerialLog (
      "  %s %s \"%s\" %s%s", BootEntrySourceDebug (Entry->Source), Entry->Id,
      Entry->Title, Counter, BootEntryIsBad (Entry) ? " (bad)" : ""
    );
  }
  *Out = V;
  return TRUE;
}

// Returns TRUE if V's drive is still there with the same device path and
// media, so its scan still holds.
STATIC BOOLEAN
StillCurrent (IN CONST BOOT_ENTRIES_VOLUME *V)
{
  OABL_BUFFER Dev = {0};
  UINT32      Id;
  BOOLEAN     Same;

  if (!GetProtocol (V->Fs, &gEfiSimpleFileSystemProtocolGuid) ||
      MediaIdOf (V->Fs, &Id) != V->HasMediaId ||
      (V->HasMediaId && Id != V->MediaId)) {
    return FALSE;
  }
  Same = PathsHandlePath (V->Fs, &Dev) && Dev.Len == V->Dev.Len &&
         CompareMem (Dev.Data, V->Dev.Data, Dev.Len) == 0;
  BufferFree (&Dev);
  return Same;
}

// The shared scan: every drive scanned so far, and whether it is out of
// date.
STATIC BOOT_ENTRIES_VOLUMES mScan;
STATIC BOOLEAN              mScanStale;

VOID
BootEntriesScan (
  IN CONST EFI_HANDLE      *Drives,
  IN UINTN                  Count,
  OUT BOOT_ENTRIES_VOLUMES *Out
)
{
  *Out = (BOOT_ENTRIES_VOLUMES){0};
  if (mScanStale) {
    BootEntriesVolumesFree (&mScan);
    mScanStale = FALSE;
  }
  for (UINTN Index = 0; Index < Count; Index++) {
    EFI_HANDLE          Fs = Drives[Index];
    BOOT_ENTRIES_VOLUME V;
    UINTN               At = 0;

    while (At < mScan.Count && mScan.Items[At].Fs != Fs) {
      At++;
    }
    if (At < mScan.Count && !StillCurrent (&mScan.Items[At])) {
      SerialLog ("volume %s changed; scanning it again", mScan.Items[At].Name);
      BootEntriesVolumeFree (&mScan.Items[At]);
      for (UINTN Later = At + 1; Later < mScan.Count; Later++) {
        mScan.Items[Later - 1] = mScan.Items[Later];
      }
      mScan.Count--;
      At = mScan.Count;
    }
    if (At == mScan.Count) {
      if (!ScanDrive (Fs, Index, &V)) {
        continue;
      }
      if (!VecPush (&mScan, V)) {
        BootEntriesVolumeFree (&V);
        continue;
      }
    }
    VecPush (Out, mScan.Items[At]);
  }
}

VOID
BootEntriesScanAll (OUT BOOT_ENTRIES_VOLUMES *Out)
{
  EFI_HANDLE *Handles = NULL;
  UINTN       Count;

  Count = LocateHandles (&gEfiSimpleFileSystemProtocolGuid, &Handles);
  BootEntriesScan (Handles, Count, Out);
  if (Handles) {
    gBS->FreePool (Handles);
  }
  // SortBy is stable, so firmware order is kept within each group.
  SortBy (Out->Items, Out->Count, sizeof (*Out->Items), RemovableFirst, NULL);
}

VOID
BootEntriesForget (VOID)
{
  mScanStale = TRUE;
}

// Gets the length of Dev before its last HD() node: the disk's own path.
// Fails if Dev has no HD() node.
STATIC BOOLEAN
DiskPathLen (
  IN CONST OABL_BUFFER *Dev,
  OUT UINTN            *Len
)
{
  UEFI_NODE Node;
  UINTN     At    = 0;
  BOOLEAN   Found = FALSE;

  while (UefiNextNode (Dev->Data, Dev->Len, &At, &Node)) {
    if (Node.Type == UEFI_TYPE_MEDIA && Node.SubType == UEFI_MEDIA_HARD_DRIVE) {
      *Len  = (UINTN)(Node.Bytes.Ptr - Dev->Data);
      Found = TRUE;
    }
  }
  return Found;
}

BOOLEAN
BootEntriesSameDisk (
  IN CONST BOOT_ENTRIES_VOLUME *Volumes,
  IN UINTN                      A,
  IN UINTN                      B
)
{
  CONST OABL_BUFFER *DevA = &Volumes[A].Dev;
  CONST OABL_BUFFER *DevB = &Volumes[B].Dev;
  UINTN              LenA;
  UINTN              LenB;

  if (A == B) {
    return TRUE;
  }
  return DiskPathLen (DevA, &LenA) && DiskPathLen (DevB, &LenB) &&
         LenA == LenB && CompareMem (DevA->Data, DevB->Data, LenA) == 0;
}

BOOLEAN
BootEntriesDiskStart (
  IN CONST BOOT_ENTRIES_VOLUME *Volumes,
  IN UINTN                      Index
)
{
  for (UINTN Before = 0; Before < Index; Before++) {
    if (BootEntriesSameDisk (Volumes, Before, Index)) {
      return FALSE;
    }
  }
  return TRUE;
}

STATIC CONST BOOT_ENTRY *
RefEntry (
  IN CONST BOOT_ENTRIES_VOLUME *Volumes,
  IN CONST BOOT_ENTRIES_REF    *Ref
)
{
  return &Volumes[Ref->Volume].Entries.Items[Ref->Entry];
}

STATIC BOOLEAN
RefLess (
  IN CONST VOID *A,
  IN CONST VOID *B,
  IN VOID       *Context
)
{
  CONST BOOT_ENTRIES_VOLUME *Volumes = Context;

  return BlsCompare (RefEntry (Volumes, A), RefEntry (Volumes, B)) < 0;
}

VOID
BootEntriesDiskOrder (
  IN CONST BOOT_ENTRIES_VOLUME *Volumes,
  IN UINTN                      Count,
  IN UINTN                      Disk,
  IN OUT BOOT_ENTRIES_REFS     *Out
)
{
  UINTN        Start   = Out->Count;
  CONST CHAR8 *Pattern = NULL;
  UINTN        Ranked;
  UINTN        Default = 0;
  BOOLEAN      Found   = FALSE;

  // The Type #1 entries and UKIs of every partition, ranked together.
  for (UINTN Volume = Disk; Volume < Count; Volume++) {
    CONST BOOT_ENTRIES_VOLUME *V = &Volumes[Volume];

    if (!BootEntriesSameDisk (Volumes, Disk, Volume)) {
      continue;
    }
    if (!Pattern) {
      Pattern = V->LoaderDefault;
    }
    for (UINTN Entry = 0; Entry < V->Entries.Count; Entry++) {
      VecPush (Out, (BOOT_ENTRIES_REF){.Volume = Volume, .Entry = Entry});
    }
  }
  Ranked = Out->Count - Start;
  SortBy (
    Out->Items + Start, Ranked, sizeof (*Out->Items), RefLess,
    (VOID *)Volumes
  );
  // The default, as BlsPickDefault picks it: the first with tries left that
  // matches loader.conf, else the first with tries left, else the first.
  for (UINTN Pass = Pattern ? 0 : 1; Pass < 2 && !Found; Pass++) {
    for (UINTN Index = 0; Index < Ranked && !Found; Index++) {
      CONST BOOT_ENTRY *Entry = RefEntry (Volumes, &Out->Items[Start + Index]);

      if (!BootEntryIsBad (Entry) &&
          (Pass == 1 || BlsGlob (Pattern, Entry->Id))) {
        Default = Index;
        Found   = TRUE;
      }
    }
  }
  if (Default) {
    // Move the default to the front, keeping the others in order.
    BOOT_ENTRIES_REF Ref = Out->Items[Start + Default];

    for (UINTN Index = Default; Index > 0; Index--) {
      Out->Items[Start + Index] = Out->Items[Start + Index - 1];
    }
    Out->Items[Start] = Ref;
  }
}

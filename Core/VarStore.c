/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026-present Open Handheld Collective
 *   https://github.com/OpenHandheldCollective
 */

#include "Core/VarStore.h"

#include "Base/Memory.h"

CONST UINT8 gVarGlobalGuid[16] = {0x61, 0xdf, 0xe4, 0x8b, 0xca, 0x93,
                                  0xd2, 0x11, 0xaa, 0x0d, 0x00, 0xe0,
                                  0x98, 0x03, 0x2b, 0x8c};
CONST UINT8 gVarLoaderGuid[16] = {0x82, 0xb0, 0x67, 0x4a, 0x4c, 0x0a,
                                  0xcf, 0x41, 0xb6, 0xc7, 0x44, 0x0b,
                                  0x29, 0xbb, 0x8c, 0x4f};
CONST UINT8 gVarSystemdGuid[16] = {0x4b, 0x64, 0xf2, 0x8c, 0x0b, 0x4b,
                                   0x8f, 0x42, 0x93, 0x87, 0x6d, 0x87,
                                   0x60, 0x50, 0xdc, 0x67};
CONST UINT8 gVarFileGuid[16] = {0xc9, 0x5f, 0xac, 0xb2, 0xb7, 0x92,
                                0xcd, 0x4a, 0xae, 0xac, 0x11, 0xe8,
                                0x18, 0xc3, 0x13, 0x0c};

// The variables VarRuntimeGet makes up, in the order GetNextVariableName
// gives them after the store's.
STATIC CONST UINT16 mRtStorageVolatile[] = u"RTStorageVolatile";
STATIC CONST UINT16 mVarToFile[]         = u"VarToFile";
STATIC CONST CHAR8  mFileName[]          = VAR_FILE_NAME;

#define OWN_NONE         ((UINTN)-1)
#define OWN_RT_STORAGE   0
#define OWN_VAR_TO_FILE  1
#define OWN_COUNT        2

// Bytes

STATIC UINT32
Rd32 (IN CONST UINT8 *P)
{
  return (UINT32)P[0] | (UINT32)P[1] << 8 | (UINT32)P[2] << 16 |
         (UINT32)P[3] << 24;
}

STATIC UINT64
Rd64 (IN CONST UINT8 *P)
{
  return (UINT64)Rd32 (P) | (UINT64)Rd32 (P + 4) << 32;
}

STATIC VOID
Wr32 (
  OUT UINT8 *P,
  IN UINT32  Value
)
{
  P[0] = (UINT8)Value;
  P[1] = (UINT8)(Value >> 8);
  P[2] = (UINT8)(Value >> 16);
  P[3] = (UINT8)(Value >> 24);
}

STATIC VOID
Wr64 (
  OUT UINT8 *P,
  IN UINT64  Value
)
{
  Wr32 (P, (UINT32)Value);
  Wr32 (P + 4, (UINT32)(Value >> 32));
}

STATIC UINTN
Align8 (IN UINTN Size)
{
  return (Size + 7) & ~(UINTN)7;
}

STATIC BOOLEAN
GuidIs (
  IN CONST UINT8 *Guid,
  IN CONST UINT8 *Want
)
{
  return CompareMem (Guid, Want, 16) == 0;
}

// TRUE if Name is Want. NameSize counts the terminator.
STATIC BOOLEAN
NameIs (
  IN CONST VOID   *Name,
  IN UINTN         NameSize,
  IN CONST UINT16 *Want,
  IN UINTN         WantSize
)
{
  return NameSize == WantSize && CompareMem (Name, Want, NameSize) == 0;
}

#define NAME_IS(Name, Size, Want) NameIs ((Name), (Size), (Want), sizeof (Want))

UINTN
VarRecordSize (
  IN UINTN NameSize,
  IN UINTN DataSize
)
{
  return Align8 (VAR_RECORD_HEADER_SIZE + NameSize + DataSize);
}

UINTN
VarNameSize (
  IN CONST VOID *Name,
  IN UINTN       Max
)
{
  CONST UINT8 *Bytes = Name;

  for (UINTN Index = 0; Index + 1 < Max; Index += 2) {
    if (Bytes[Index] == 0 && Bytes[Index + 1] == 0) {
      return Index + 2;
    }
  }
  return 0;
}

// Reads the record at Offset in Bytes, which end at End. FALSE if it
// doesn't fit.
STATIC BOOLEAN
RecordAt (
  IN CONST UINT8 *Bytes,
  IN UINTN        Offset,
  IN UINTN        End,
  OUT VAR_RECORD *Record,
  OUT UINTN      *Next
)
{
  CONST UINT8 *P;
  UINTN        Room;
  UINT32       NameSize;
  UINT32       DataSize;

  if (Offset >= End || End - Offset < VAR_RECORD_HEADER_SIZE) {
    return FALSE;
  }
  P        = Bytes + Offset;
  Room     = End - Offset - VAR_RECORD_HEADER_SIZE;
  NameSize = Rd32 (P + 20);
  DataSize = Rd32 (P + 24);
  if (NameSize < 4 || (NameSize & 1) || NameSize > Room ||
      DataSize > Room - NameSize ||
      VarRecordSize (NameSize, DataSize) > End - Offset) {
    return FALSE;
  }
  Record->Guid       = P;
  Record->Attributes = Rd32 (P + 16);
  Record->Name       = P + VAR_RECORD_HEADER_SIZE;
  Record->NameSize   = NameSize;
  Record->Data       = P + VAR_RECORD_HEADER_SIZE + NameSize;
  Record->DataSize   = DataSize;
  Record->Flags      = Rd32 (P + 28);
  *Next              = Offset + VarRecordSize (NameSize, DataSize);
  return TRUE;
}

STATIC VOID
WriteHeader (
  OUT UINT8      *P,
  IN CONST UINT8 *Guid,
  IN UINT32       Attributes,
  IN UINTN        NameSize,
  IN UINTN        DataSize,
  IN UINT32       Flags
)
{
  CopyMem (P, Guid, 16);
  Wr32 (P + 16, Attributes);
  Wr32 (P + 20, (UINT32)NameSize);
  Wr32 (P + 24, (UINT32)DataSize);
  Wr32 (P + 28, Flags);
}

// Store

BOOLEAN
VarStoreAt (
  IN CONST VAR_STORE *Store,
  IN UINTN            Offset,
  OUT VAR_RECORD     *Record,
  OUT UINTN          *Next
)
{
  return RecordAt (Store->Base, Offset, Store->Used, Record, Next);
}

BOOLEAN
VarStoreFind (
  IN CONST VAR_STORE *Store,
  IN CONST VOID      *Name,
  IN UINTN            NameSize,
  IN CONST UINT8     *Guid,
  OUT UINTN          *Offset,
  OUT VAR_RECORD     *Record
)
{
  UINTN At = 0;
  UINTN Next;

  while (VarStoreAt (Store, At, Record, &Next)) {
    if (Record->NameSize == NameSize && GuidIs (Record->Guid, Guid) &&
        CompareMem (Record->Name, Name, NameSize) == 0) {
      *Offset = At;
      return TRUE;
    }
    At = Next;
  }
  return FALSE;
}

BOOLEAN
VarStoreAdd (
  IN OUT VAR_STORE *Store,
  IN CONST VOID    *Name,
  IN UINTN          NameSize,
  IN CONST UINT8   *Guid,
  IN UINT32         Attributes,
  IN CONST VOID    *Data,
  IN UINTN          DataSize,
  IN UINT32         Flags
)
{
  UINTN  Size;
  UINT8 *P;

  if (NameSize > Store->Capacity || DataSize > Store->Capacity) {
    return FALSE;
  }
  Size = VarRecordSize (NameSize, DataSize);
  if (Size > Store->Capacity - Store->Used) {
    return FALSE;
  }
  P = Store->Base + Store->Used;
  // Data first, since it may lie where the header and name go.
  CopyMem (P + VAR_RECORD_HEADER_SIZE + NameSize, Data, DataSize);
  CopyMem (P + VAR_RECORD_HEADER_SIZE, Name, NameSize);
  WriteHeader (P, Guid, Attributes, NameSize, DataSize, Flags);
  ZeroMem (
    P + VAR_RECORD_HEADER_SIZE + NameSize + DataSize,
    Size - VAR_RECORD_HEADER_SIZE - NameSize - DataSize
  );
  Store->Used += Size;
  return TRUE;
}

// Makes the record at Offset NewSize bytes, moving the records after it.
STATIC BOOLEAN
Resize (
  IN OUT VAR_STORE *Store,
  IN UINTN          Offset,
  IN UINTN          OldSize,
  IN UINTN          NewSize
)
{
  if (NewSize > OldSize && NewSize - OldSize > Store->Capacity - Store->Used) {
    return FALSE;
  }
  CopyMem (
    Store->Base + Offset + NewSize, Store->Base + Offset + OldSize,
    Store->Used - Offset - OldSize
  );
  Store->Used = Store->Used - OldSize + NewSize;
  return TRUE;
}

STATIC VOID
Remove (
  IN OUT VAR_STORE  *Store,
  IN UINTN           Offset,
  IN CONST VAR_RECORD *Record
)
{
  Resize (
    Store, Offset, VarRecordSize (Record->NameSize, Record->DataSize), 0
  );
}

// Gives the record at Offset new attributes, data and flags, in place.
// Data must lie outside the store. FALSE, record unchanged, if it doesn't
// fit.
STATIC BOOLEAN
Rewrite (
  IN OUT VAR_STORE    *Store,
  IN UINTN             Offset,
  IN CONST VAR_RECORD *Old,
  IN UINT32            Attributes,
  IN CONST VOID       *Data,
  IN UINTN             DataSize,
  IN UINT32            Flags
)
{
  UINTN  NameSize = Old->NameSize;
  UINTN  NewSize;
  UINT8 *P;

  if (DataSize > Store->Capacity) {
    return FALSE;
  }
  NewSize = VarRecordSize (NameSize, DataSize);
  if (!Resize (
        Store, Offset, VarRecordSize (NameSize, Old->DataSize), NewSize
      )) {
    return FALSE;
  }
  P = Store->Base + Offset;
  Wr32 (P + 16, Attributes);
  Wr32 (P + 24, (UINT32)DataSize);
  Wr32 (P + 28, Flags);
  CopyMem (P + VAR_RECORD_HEADER_SIZE + NameSize, Data, DataSize);
  ZeroMem (
    P + VAR_RECORD_HEADER_SIZE + NameSize + DataSize,
    NewSize - VAR_RECORD_HEADER_SIZE - NameSize - DataSize
  );
  return TRUE;
}

// Adds Data to the end of the record at Offset's data.
STATIC BOOLEAN
Append (
  IN OUT VAR_STORE    *Store,
  IN UINTN             Offset,
  IN CONST VAR_RECORD *Old,
  IN CONST VOID       *Data,
  IN UINTN             DataSize,
  IN UINT32            Flags
)
{
  UINTN  NameSize = Old->NameSize;
  UINTN  OldData  = Old->DataSize;
  UINTN  NewSize;
  UINT8 *P;

  if (DataSize > Store->Capacity) {
    return FALSE;
  }
  NewSize = VarRecordSize (NameSize, OldData + DataSize);
  if (!Resize (Store, Offset, VarRecordSize (NameSize, OldData), NewSize)) {
    return FALSE;
  }
  P = Store->Base + Offset;
  Wr32 (P + 24, (UINT32)(OldData + DataSize));
  Wr32 (P + 28, Flags);
  CopyMem (P + VAR_RECORD_HEADER_SIZE + NameSize + OldData, Data, DataSize);
  ZeroMem (
    P + VAR_RECORD_HEADER_SIZE + NameSize + OldData + DataSize,
    NewSize - VAR_RECORD_HEADER_SIZE - NameSize - OldData - DataSize
  );
  return TRUE;
}

BOOLEAN
VarStoreMirror (
  IN OUT VAR_STORE *Store,
  IN CONST VOID    *Name,
  IN CONST UINT8   *Guid,
  IN UINT32         Attributes,
  IN UINTN          DataSize,
  IN CONST VOID    *Data
)
{
  UINTN      NameSize = VarNameSize (Name, VAR_NAME_MAX);
  BOOLEAN    AppendIt = (Attributes & VAR_ATTR_APPEND_WRITE) != 0;
  UINT32     Bare     = Attributes & ~VAR_ATTR_APPEND_WRITE;
  BOOLEAN    Found;
  BOOLEAN    Done;
  UINTN      Offset;
  VAR_RECORD Record;

  if (NameSize < 4) {
    return FALSE;
  }
  Found = VarStoreFind (Store, Name, NameSize, Guid, &Offset, &Record);
  if ((!AppendIt && (Bare == 0 || DataSize == 0)) ||
      (Found && !AppendIt && !(Bare & VAR_ATTR_RUNTIME_ACCESS)) ||
      (!Found && !(Bare & VAR_ATTR_RUNTIME_ACCESS))) {
    if (Found) {
      Remove (Store, Offset, &Record);
    }
    return TRUE;
  }
  if (Found && !(Record.Flags & VAR_FLAG_DELETED)) {
    Done = AppendIt
             ? Append (Store, Offset, &Record, Data, DataSize, Record.Flags)
             : Rewrite (Store, Offset, &Record, Bare, Data, DataSize, 0);
    if (!Done) {
      // Better gone than stale.
      Remove (Store, Offset, &Record);
    }
    return Done;
  }
  if (Found) {
    Remove (Store, Offset, &Record);
  }
  if (DataSize == 0) {
    return TRUE;
  }
  return VarStoreAdd (Store, Name, NameSize, Guid, Bare, Data, DataSize, 0);
}

// Runtime services

// Which of the made-up variables Name is, or OWN_NONE.
STATIC UINTN
OwnIndex (
  IN CONST VOID  *Name,
  IN UINTN        NameSize,
  IN CONST UINT8 *Guid
)
{
  if (!GuidIs (Guid, gVarFileGuid)) {
    return OWN_NONE;
  }
  if (NAME_IS (Name, NameSize, mRtStorageVolatile)) {
    return OWN_RT_STORAGE;
  }
  if (NAME_IS (Name, NameSize, mVarToFile)) {
    return OWN_VAR_TO_FILE;
  }
  return OWN_NONE;
}

BOOLEAN
VarRuntimeIsOwn (
  IN CONST VOID  *Name,
  IN CONST UINT8 *Guid
)
{
  UINTN NameSize = VarNameSize (Name, VAR_NAME_MAX);

  return NameSize && OwnIndex (Name, NameSize, Guid) != OWN_NONE;
}

// Copies out a variable's data, as GetVariable does.
STATIC VAR_STATUS
GiveData (
  IN UINT32       Attributes,
  IN CONST VOID  *Bytes,
  IN UINTN        Size,
  OUT UINT32     *OutAttributes OPTIONAL,
  IN OUT UINTN   *DataSize,
  OUT VOID       *Data OPTIONAL
)
{
  if (OutAttributes) {
    *OutAttributes = Attributes;
  }
  if (*DataSize < Size) {
    *DataSize = Size;
    return VAR_BUFFER_TOO_SMALL;
  }
  if (!Data) {
    return VAR_INVALID_PARAMETER;
  }
  CopyMem (Data, Bytes, Size);
  *DataSize = Size;
  return VAR_OK;
}

VAR_STATUS
VarRuntimeGet (
  IN CONST VAR_RUNTIME *Runtime,
  IN CONST VOID        *Name,
  IN CONST UINT8       *Guid,
  OUT UINT32           *Attributes OPTIONAL,
  IN OUT UINTN         *DataSize,
  OUT VOID             *Data OPTIONAL
)
{
  UINTN      NameSize;
  UINTN      Offset;
  UINTN      Size;
  VAR_RECORD Record;

  if (!Name || !Guid || !DataSize) {
    return VAR_INVALID_PARAMETER;
  }
  NameSize = VarNameSize (Name, VAR_NAME_MAX);
  if (NameSize < 4) {
    return VAR_NOT_FOUND;
  }
  switch (OwnIndex (Name, NameSize, Guid)) {
    case OWN_RT_STORAGE:
      return GiveData (
        VAR_ATTR_BS_RT, mFileName, sizeof (mFileName), Attributes, DataSize,
        Data
      );
    case OWN_VAR_TO_FILE:
      Size = VarFileSize (&Runtime->Store);
      if (Attributes) {
        *Attributes = VAR_ATTR_BS_RT;
      }
      if (*DataSize < Size) {
        *DataSize = Size;
        return VAR_BUFFER_TOO_SMALL;
      }
      if (!Data) {
        return VAR_INVALID_PARAMETER;
      }
      VarFileWrite (
        &Runtime->Store, Runtime->FileId, Runtime->FileGeneration, Data
      );
      *DataSize = Size;
      return VAR_OK;
    default:
      break;
  }
  if (!VarStoreFind (&Runtime->Store, Name, NameSize, Guid, &Offset, &Record) ||
      (Record.Flags & VAR_FLAG_DELETED)) {
    return VAR_NOT_FOUND;
  }
  return GiveData (
    Record.Attributes, Record.Data, Record.DataSize, Attributes, DataSize, Data
  );
}

// The first live record at or after Offset.
STATIC BOOLEAN
LiveFrom (
  IN CONST VAR_STORE *Store,
  IN UINTN            Offset,
  OUT VAR_RECORD     *Record
)
{
  UINTN Next;

  while (VarStoreAt (Store, Offset, Record, &Next)) {
    if (!(Record->Flags & VAR_FLAG_DELETED)) {
      return TRUE;
    }
    Offset = Next;
  }
  return FALSE;
}

VAR_STATUS
VarRuntimeGetNext (
  IN CONST VAR_RUNTIME *Runtime,
  IN OUT UINTN         *NameSize,
  IN OUT VOID          *Name,
  IN OUT UINT8         *Guid
)
{
  CONST VAR_STORE *Store = &Runtime->Store;
  UINTN            InSize;
  UINTN            Own = OWN_NONE;
  UINTN            Offset;
  UINTN            Next;
  VAR_RECORD       Record;
  CONST VOID      *OutName;
  UINTN            OutSize;
  CONST UINT8     *OutGuid;

  if (!NameSize || !Name || !Guid) {
    return VAR_INVALID_PARAMETER;
  }
  InSize = VarNameSize (Name, *NameSize);
  if (!InSize) {
    return VAR_INVALID_PARAMETER;
  }
  if (InSize == 2) {
    // The first is the store's, else a made-up one.
    if (!LiveFrom (Store, 0, &Record)) {
      Own = OWN_RT_STORAGE;
    }
  } else {
    Own = OwnIndex (Name, InSize, Guid);
    if (Own != OWN_NONE) {
      Own++;
    } else {
      if (!VarStoreFind (Store, Name, InSize, Guid, &Offset, &Record) ||
          (Record.Flags & VAR_FLAG_DELETED)) {
        return VAR_INVALID_PARAMETER;
      }
      VarStoreAt (Store, Offset, &Record, &Next);
      if (!LiveFrom (Store, Next, &Record)) {
        Own = OWN_RT_STORAGE;
      }
    }
  }
  if (Own == OWN_NONE) {
    OutName = Record.Name;
    OutSize = Record.NameSize;
    OutGuid = Record.Guid;
  } else if (Own == OWN_RT_STORAGE) {
    OutName = mRtStorageVolatile;
    OutSize = sizeof (mRtStorageVolatile);
    OutGuid = gVarFileGuid;
  } else if (Own == OWN_VAR_TO_FILE) {
    OutName = mVarToFile;
    OutSize = sizeof (mVarToFile);
    OutGuid = gVarFileGuid;
  } else {
    return VAR_NOT_FOUND;
  }
  if (*NameSize < OutSize) {
    *NameSize = OutSize;
    return VAR_BUFFER_TOO_SMALL;
  }
  CopyMem (Name, OutName, OutSize);
  CopyMem (Guid, OutGuid, 16);
  *NameSize = OutSize;
  return VAR_OK;
}

VAR_STATUS
VarRuntimeSet (
  IN OUT VAR_RUNTIME *Runtime,
  IN CONST VOID      *Name,
  IN CONST UINT8     *Guid,
  IN UINT32           Attributes,
  IN UINTN            DataSize,
  IN CONST VOID      *Data OPTIONAL
)
{
  VAR_STORE *Store    = &Runtime->Store;
  BOOLEAN    AppendIt = (Attributes & VAR_ATTR_APPEND_WRITE) != 0;
  UINT32     Bare     = Attributes & ~VAR_ATTR_APPEND_WRITE;
  UINTN      NameSize;
  UINTN      Offset;
  VAR_RECORD Record;
  BOOLEAN    Found;
  BOOLEAN    Live;
  UINT64     Total;

  if (!Name || !Guid || (DataSize && !Data)) {
    return VAR_INVALID_PARAMETER;
  }
  NameSize = VarNameSize (Name, VAR_NAME_MAX);
  if (NameSize < 4) {
    return VAR_INVALID_PARAMETER;
  }
  if (OwnIndex (Name, NameSize, Guid) != OWN_NONE) {
    return VAR_WRITE_PROTECTED;
  }
  // The checks edk2 makes, in its order. Unknown bits, runtime without boot
  // service access, auth or hardware error records, and no runtime access.
  if ((Bare & ~0xFFu) ||
      (Bare & VAR_ATTR_BS_RT) == VAR_ATTR_RUNTIME_ACCESS ||
      (Bare & (VAR_ATTR_AUTH | VAR_ATTR_HARDWARE_ERROR)) ||
      (Bare && !(Bare & VAR_ATTR_RUNTIME_ACCESS))) {
    return VAR_INVALID_PARAMETER;
  }
  Found = VarStoreFind (Store, Name, NameSize, Guid, &Offset, &Record);
  Live  = Found && !(Record.Flags & VAR_FLAG_DELETED);
  // Volatile variables are read-only at runtime. Authenticated ones can't
  // be written without auth.
  if (Live && (!(Record.Attributes & VAR_ATTR_NON_VOLATILE) ||
               (Record.Attributes & VAR_ATTR_AUTH))) {
    return VAR_WRITE_PROTECTED;
  }
  if (!AppendIt && (Bare == 0 || DataSize == 0)) {
    if (!Live) {
      return VAR_NOT_FOUND;
    }
    if (Bare && Bare != Record.Attributes) {
      return VAR_INVALID_PARAMETER;
    }
    // A tombstone is always smaller, so this can't fail.
    Rewrite (
      Store, Offset, &Record, Record.Attributes, NULL, 0,
      VAR_FLAG_DELETED | VAR_FLAG_DIRTY
    );
    return VAR_OK;
  }
  if (Live && Bare != Record.Attributes) {
    return VAR_INVALID_PARAMETER;
  }
  if (!(Bare & VAR_ATTR_NON_VOLATILE)) {
    return VAR_INVALID_PARAMETER;
  }
  Total = (UINT64)NameSize + DataSize +
          (Live && AppendIt ? Record.DataSize : 0);
  if (Total > Runtime->MaxVariableSize) {
    return VAR_INVALID_PARAMETER;
  }
  if (AppendIt && DataSize == 0) {
    return VAR_OK;
  }
  if (Live && AppendIt) {
    return Append (Store, Offset, &Record, Data, DataSize, VAR_FLAG_DIRTY)
             ? VAR_OK
             : VAR_OUT_OF_RESOURCES;
  }
  if (Found) {
    return Rewrite (Store, Offset, &Record, Bare, Data, DataSize, VAR_FLAG_DIRTY)
             ? VAR_OK
             : VAR_OUT_OF_RESOURCES;
  }
  return VarStoreAdd (
           Store, Name, NameSize, Guid, Bare, Data, DataSize, VAR_FLAG_DIRTY
         )
           ? VAR_OK
           : VAR_OUT_OF_RESOURCES;
}

VAR_STATUS
VarRuntimeQuery (
  IN CONST VAR_RUNTIME *Runtime,
  IN UINT32             Attributes,
  OUT UINT64           *MaximumStorage,
  OUT UINT64           *RemainingStorage,
  OUT UINT64           *MaximumVariableSize
)
{
  UINT64 Free;
  UINT64 Room;

  if (!MaximumStorage || !RemainingStorage || !MaximumVariableSize ||
      Attributes == 0 ||
      (Attributes & VAR_ATTR_BS_RT) == VAR_ATTR_RUNTIME_ACCESS ||
      !(Attributes & VAR_ATTR_RUNTIME_ACCESS)) {
    return VAR_INVALID_PARAMETER;
  }
  if (Attributes & (VAR_ATTR_AUTH | VAR_ATTR_HARDWARE_ERROR)) {
    return VAR_UNSUPPORTED;
  }
  Free = Runtime->Store.Capacity - Runtime->Store.Used;
  Room = Free > VAR_RECORD_HEADER_SIZE + 8 ? Free - VAR_RECORD_HEADER_SIZE - 8
                                           : 0;
  *MaximumStorage      = Runtime->Store.Capacity;
  *RemainingStorage    = Free;
  *MaximumVariableSize =
    Runtime->MaxVariableSize < Room ? Runtime->MaxVariableSize : Room;
  return VAR_OK;
}

// File

// TRUE if the record goes in the file.
STATIC BOOLEAN
InFile (IN CONST VAR_RECORD *Record)
{
  return (Record->Flags & VAR_FLAG_DIRTY) &&
         (Record->Attributes & VAR_ATTR_NON_VOLATILE);
}

UINTN
VarFileSize (IN CONST VAR_STORE *Store)
{
  UINTN      Size = VAR_FILE_HEADER_SIZE;
  UINTN      At   = 0;
  UINTN      Next;
  VAR_RECORD Record;

  while (VarStoreAt (Store, At, &Record, &Next)) {
    if (InFile (&Record)) {
      Size += VarRecordSize (Record.NameSize, Record.DataSize);
    }
    At = Next;
  }
  return Size;
}

VOID
VarFileWrite (
  IN CONST VAR_STORE *Store,
  IN UINT64           Id,
  IN UINT32           Generation,
  OUT UINT8          *Out
)
{
  UINTN      Length = VAR_FILE_HEADER_SIZE;
  UINT32     Count  = 0;
  UINTN      At     = 0;
  UINTN      Next;
  VAR_RECORD Record;

  while (VarStoreAt (Store, At, &Record, &Next)) {
    if (InFile (&Record)) {
      UINTN Size = VarRecordSize (Record.NameSize, Record.DataSize);

      CopyMem (Out + Length, Store->Base + At, Size);
      Wr32 (Out + Length + 28, Record.Flags & VAR_FLAG_DELETED);
      Length += Size;
      Count++;
    }
    At = Next;
  }
  CopyMem (Out, VAR_FILE_MAGIC, 8);
  Wr32 (Out + 8, (UINT32)Length);
  Wr64 (Out + 16, Id);
  Wr32 (Out + 24, Generation);
  Wr32 (Out + 28, Count);
  Wr32 (Out + 12, VarCrc32 (Out + 16, Length - 16));
}

BOOLEAN
VarFileCheck (
  IN CONST UINT8    *Bytes,
  IN UINTN           Size,
  OUT VAR_FILE_INFO *Info
)
{
  UINTN      Length;
  UINTN      At;
  UINT32     Count = 0;
  VAR_RECORD Record;

  if (Size < VAR_FILE_HEADER_SIZE ||
      CompareMem (Bytes, VAR_FILE_MAGIC, 8) != 0) {
    return FALSE;
  }
  Length = Rd32 (Bytes + 8);
  if (Length < VAR_FILE_HEADER_SIZE || Length > Size ||
      VarCrc32 (Bytes + 16, Length - 16) != Rd32 (Bytes + 12)) {
    return FALSE;
  }
  for (At = VAR_FILE_HEADER_SIZE; At < Length; Count++) {
    BOOLEAN Deleted;

    if (!RecordAt (Bytes, At, Length, &Record, &At)) {
      return FALSE;
    }
    Deleted = (Record.Flags & VAR_FLAG_DELETED) != 0;
    if ((Record.Flags & ~VAR_FLAG_DELETED) ||
        VarNameSize (Record.Name, Record.NameSize) != Record.NameSize ||
        Deleted != (Record.DataSize == 0)) {
      return FALSE;
    }
  }
  if (At != Length || Count != Rd32 (Bytes + 28)) {
    return FALSE;
  }
  Info->Id         = Rd64 (Bytes + 16);
  Info->Generation = Rd32 (Bytes + 24);
  Info->Count      = Count;
  Info->Length     = Length;
  return TRUE;
}

BOOLEAN
VarFileNext (
  IN CONST UINT8         *Bytes,
  IN CONST VAR_FILE_INFO *Info,
  IN OUT UINTN           *Offset,
  OUT VAR_RECORD         *Record
)
{
  return RecordAt (Bytes, *Offset, Info->Length, Record, Offset);
}

STATIC CONST UINT16 mBootOrder[]                  = u"BootOrder";
STATIC CONST UINT16 mBootNext[]                   = u"BootNext";
STATIC CONST UINT16 mLoaderEntryOneShot[]         = u"LoaderEntryOneShot";
STATIC CONST UINT16 mLoaderEntryDefault[]         = u"LoaderEntryDefault";
STATIC CONST UINT16 mLoaderConfigTimeout[]        = u"LoaderConfigTimeout";
STATIC CONST UINT16 mLoaderConfigTimeoutOneShot[] = u"LoaderConfigTimeoutOneShot";
STATIC CONST UINT16 mFactoryResetRequest[]        = u"FactoryResetRequest";

// The UCS-2 character at Index.
STATIC UINT16
CharAt (
  IN CONST UINT8 *Name,
  IN UINTN        Index
)
{
  return (UINT16)(Name[2 * Index] | Name[2 * Index + 1] << 8);
}

// Boot####, with four upper-case hex digits.
STATIC BOOLEAN
IsBootOption (
  IN CONST UINT8 *Name,
  IN UINTN        NameSize
)
{
  STATIC CONST CHAR8 Boot[] = "Boot";

  if (NameSize != 9 * 2) {
    return FALSE;
  }
  for (UINTN Index = 0; Index < 8; Index++) {
    UINT16 C = CharAt (Name, Index);

    if (Index < 4 ? C != (UINT8)Boot[Index]
                  : !((C >= '0' && C <= '9') || (C >= 'A' && C <= 'F'))) {
      return FALSE;
    }
  }
  return TRUE;
}

BOOLEAN
VarFileAllowed (IN CONST VAR_RECORD *Record)
{
  CONST UINT8 *Name = Record->Name;
  UINTN        Size = Record->NameSize;

  if (Record->Attributes != VAR_ATTR_NV_BS_RT) {
    return FALSE;
  }
  if (GuidIs (Record->Guid, gVarGlobalGuid)) {
    return IsBootOption (Name, Size) || NAME_IS (Name, Size, mBootOrder) ||
           NAME_IS (Name, Size, mBootNext);
  }
  if (GuidIs (Record->Guid, gVarLoaderGuid)) {
    return NAME_IS (Name, Size, mLoaderEntryOneShot) ||
           NAME_IS (Name, Size, mLoaderEntryDefault) ||
           NAME_IS (Name, Size, mLoaderConfigTimeout) ||
           NAME_IS (Name, Size, mLoaderConfigTimeoutOneShot);
  }
  if (GuidIs (Record->Guid, gVarSystemdGuid)) {
    return NAME_IS (Name, Size, mFactoryResetRequest);
  }
  return FALSE;
}

// Four bits at a time, so the table stays small and the driver quick.
STATIC CONST UINT32 mCrcNibble[16] = {
  0x00000000, 0x1DB71064, 0x3B6E20C8, 0x26D930AC, 0x76DC4190, 0x6B6B51F4,
  0x4DB26158, 0x5005713C, 0xEDB88320, 0xF00F9344, 0xD6D6A3E8, 0xCB61B38C,
  0x9B64C2B0, 0x86D3D2D4, 0xA00AE278, 0xBDBDF21C,
};

UINT32
VarCrc32 (
  IN CONST UINT8 *Bytes,
  IN UINTN        Size
)
{
  UINT32 Crc = ~0u;

  for (UINTN Index = 0; Index < Size; Index++) {
    Crc ^= Bytes[Index];
    Crc = (Crc >> 4) ^ mCrcNibble[Crc & 15];
    Crc = (Crc >> 4) ^ mCrcNibble[Crc & 15];
  }
  return ~Crc;
}

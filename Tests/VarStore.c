/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026-present Open Handheld Collective
 *   https://github.com/OpenHandheldCollective
 */

/**
  Host tests for Core/VarStore: the runtime store, the four variable
  services as they answer after ExitBootServices, VarToFile and the checks
  OpenABL makes before applying a file. Run with "make test".
*/

#include <stdio.h>
#include <string.h>

#include "Base/Memory.h"
#include "Core/VarStore.h"

STATIC UINTN mFailed;
STATIC UINTN mRun;

#define CHECK(Cond)                                              \
  do {                                                           \
    mRun++;                                                      \
    if (!(Cond)) {                                               \
      mFailed++;                                                 \
      fprintf (stderr, "%s:%d: %s\n", __FILE__, __LINE__, #Cond); \
    }                                                            \
  } while (0)

#define NV_BS_RT VAR_ATTR_NV_BS_RT
#define BS_RT    VAR_ATTR_BS_RT

STATIC CONST UINT8 mOtherGuid[16] = {1, 2, 3, 4, 5, 6, 7, 8,
                                     9, 10, 11, 12, 13, 14, 15, 16};

STATIC UINT8 mBytes[4096] __attribute__ ((aligned (8)));

// A runtime over a fresh store of Capacity bytes.
STATIC VAR_RUNTIME
Fresh (IN UINTN Capacity)
{
  VAR_RUNTIME Runtime;

  memset (mBytes, 0xA5, sizeof (mBytes));
  memset (&Runtime, 0, sizeof (Runtime));
  Runtime.Store.Base      = mBytes;
  Runtime.Store.Capacity  = Capacity;
  Runtime.FileId          = 0x1122334455667788ull;
  Runtime.FileGeneration  = 3;
  Runtime.MaxVariableSize = 1024;
  return Runtime;
}

// Snapshot-style add of a clean variable.
STATIC BOOLEAN
Snap (
  IN OUT VAR_RUNTIME *Runtime,
  IN CONST UINT16    *Name,
  IN UINTN            NameSize,
  IN CONST UINT8     *Guid,
  IN UINT32           Attributes,
  IN CONST CHAR8     *Data
)
{
  return VarStoreAdd (
    &Runtime->Store, Name, NameSize, Guid, Attributes, Data, strlen (Data), 0
  );
}

#define SNAP(R, Name, Guid, Attr, Data) \
  Snap ((R), (Name), sizeof (Name), (Guid), (Attr), (Data))

STATIC VAR_STATUS
Get (
  IN CONST VAR_RUNTIME *Runtime,
  IN CONST UINT16      *Name,
  IN CONST UINT8       *Guid,
  OUT UINT32           *Attributes,
  OUT UINT8            *Out,
  IN OUT UINTN         *Size
)
{
  return VarRuntimeGet (Runtime, Name, Guid, Attributes, Size, Out);
}

STATIC VOID
TestCrc (VOID)
{
  UINT8 Data[300];

  CHECK (VarCrc32 ((CONST UINT8 *)"123456789", 9) == 0xCBF43926u);
  for (UINTN Index = 0; Index < sizeof (Data); Index++) {
    Data[Index] = (UINT8)(Index * 7 + 3);
  }
  CHECK (VarCrc32 (Data, sizeof (Data)) == CalculateCrc32 (Data, sizeof (Data)));
  CHECK (VarCrc32 (Data, 0) == 0);
}

STATIC VOID
TestNames (VOID)
{
  CHECK (VarNameSize (u"Abc", 8) == 8);
  CHECK (VarNameSize (u"Abc", 7) == 0);
  CHECK (VarNameSize (u"", 2) == 2);
  CHECK (VarNameSize (u"", 1) == 0);
  CHECK (VarRecordSize (8, 0) == 40);
  CHECK (VarRecordSize (8, 1) == 48);
}

STATIC VOID
TestGet (VOID)
{
  VAR_RUNTIME Runtime = Fresh (sizeof (mBytes));
  UINT8       Out[64];
  UINTN       Size;
  UINT32      Attributes = 0;

  CHECK (SNAP (&Runtime, u"BootOrder", gVarGlobalGuid, NV_BS_RT, "\x01"));
  CHECK (SNAP (&Runtime, u"SecureBoot", gVarGlobalGuid, BS_RT, "\x00x"));

  Size = 0;
  CHECK (
    Get (&Runtime, u"BootOrder", gVarGlobalGuid, &Attributes, NULL, &Size) ==
    VAR_BUFFER_TOO_SMALL
  );
  CHECK (Size == 1 && Attributes == NV_BS_RT);
  Size = sizeof (Out);
  CHECK (
    Get (&Runtime, u"BootOrder", gVarGlobalGuid, NULL, Out, &Size) == VAR_OK
  );
  CHECK (Size == 1 && Out[0] == 1);
  // Enough room but no buffer.
  Size = sizeof (Out);
  CHECK (
    Get (&Runtime, u"BootOrder", gVarGlobalGuid, NULL, NULL, &Size) ==
    VAR_INVALID_PARAMETER
  );
  Size = sizeof (Out);
  CHECK (
    Get (&Runtime, u"BootOrder", mOtherGuid, NULL, Out, &Size) == VAR_NOT_FOUND
  );
  CHECK (
    Get (&Runtime, u"Nope", gVarGlobalGuid, NULL, Out, &Size) == VAR_NOT_FOUND
  );
  CHECK (Get (&Runtime, u"", gVarGlobalGuid, NULL, Out, &Size) == VAR_NOT_FOUND);
  CHECK (
    VarRuntimeGet (&Runtime, NULL, gVarGlobalGuid, NULL, &Size, Out) ==
    VAR_INVALID_PARAMETER
  );

  // RTStorageVolatile names the file, with its terminator.
  Size = sizeof (Out);
  CHECK (
    Get (
      &Runtime, u"RTStorageVolatile", gVarFileGuid, &Attributes, Out, &Size
    ) == VAR_OK
  );
  CHECK (Size == sizeof (VAR_FILE_NAME));
  CHECK (memcmp (Out, VAR_FILE_NAME, sizeof (VAR_FILE_NAME)) == 0);
  CHECK (Attributes == BS_RT);
  CHECK (VarRuntimeIsOwn (u"VarToFile", gVarFileGuid));
  CHECK (!VarRuntimeIsOwn (u"VarToFile", gVarGlobalGuid));
  CHECK (!VarRuntimeIsOwn (u"BootOrder", gVarFileGuid));
}

// Enumerates with GetNextVariableName, joining the names with ','.
STATIC UINTN
Enumerate (
  IN CONST VAR_RUNTIME *Runtime,
  OUT CHAR8            *Names,
  IN UINTN              Size
)
{
  UINT16     Name[128] = {0};
  UINT8      Guid[16]  = {0};
  UINTN      Count     = 0;
  VAR_STATUS Status;

  Names[0] = 0;
  for (;;) {
    UINTN NameSize = sizeof (Name);
    UINTN Length   = strlen (Names);

    Status = VarRuntimeGetNext (Runtime, &NameSize, Name, Guid);
    if (Status != VAR_OK) {
      break;
    }
    Count++;
    if (Length && Length + 1 < Size) {
      Names[Length++] = ',';
    }
    for (UINTN Index = 0; Name[Index] && Length + 1 < Size; Index++) {
      Names[Length++] = (CHAR8)Name[Index];
    }
    Names[Length] = 0;
  }
  CHECK (Status == VAR_NOT_FOUND);
  return Count;
}

STATIC VOID
TestGetNext (VOID)
{
  VAR_RUNTIME Runtime = Fresh (sizeof (mBytes));
  CHAR8       Names[256];
  UINT16      Name[32];
  UINT8       Guid[16];
  UINTN       NameSize;

  // An empty store still has the made-up two.
  CHECK (Enumerate (&Runtime, Names, sizeof (Names)) == 2);
  CHECK (strcmp (Names, "RTStorageVolatile,VarToFile") == 0);

  CHECK (SNAP (&Runtime, u"BootOrder", gVarGlobalGuid, NV_BS_RT, "\x01"));
  CHECK (SNAP (&Runtime, u"Lang", gVarGlobalGuid, NV_BS_RT, "eng"));
  CHECK (Enumerate (&Runtime, Names, sizeof (Names)) == 4);
  CHECK (strcmp (Names, "BootOrder,Lang,RTStorageVolatile,VarToFile") == 0);

  // A buffer that's too small gets the size needed.
  memcpy (Name, u"", 2);
  NameSize = 4;
  CHECK (
    VarRuntimeGetNext (&Runtime, &NameSize, Name, Guid) == VAR_BUFFER_TOO_SMALL
  );
  CHECK (NameSize == sizeof (u"BootOrder"));
  // A name that isn't there, or isn't terminated within the size.
  memcpy (Name, u"Nope", sizeof (u"Nope"));
  memcpy (Guid, gVarGlobalGuid, 16);
  NameSize = sizeof (Name);
  CHECK (
    VarRuntimeGetNext (&Runtime, &NameSize, Name, Guid) ==
    VAR_INVALID_PARAMETER
  );
  memcpy (Name, u"BootOrder", sizeof (u"BootOrder"));
  NameSize = 6;
  CHECK (
    VarRuntimeGetNext (&Runtime, &NameSize, Name, Guid) ==
    VAR_INVALID_PARAMETER
  );

  // A deleted variable is skipped, and a recreated one comes back in its
  // place.
  CHECK (
    VarRuntimeSet (&Runtime, u"BootOrder", gVarGlobalGuid, 0, 0, NULL) ==
    VAR_OK
  );
  CHECK (Enumerate (&Runtime, Names, sizeof (Names)) == 3);
  CHECK (strcmp (Names, "Lang,RTStorageVolatile,VarToFile") == 0);
  CHECK (
    VarRuntimeSet (
      &Runtime, u"BootOrder", gVarGlobalGuid, NV_BS_RT, 2, "\x02\x00"
    ) == VAR_OK
  );
  CHECK (Enumerate (&Runtime, Names, sizeof (Names)) == 4);
  CHECK (strcmp (Names, "BootOrder,Lang,RTStorageVolatile,VarToFile") == 0);
}

STATIC VOID
TestSet (VOID)
{
  VAR_RUNTIME Runtime = Fresh (sizeof (mBytes));
  UINT8       Out[64];
  UINTN       Size;
  UINT32      Attributes;
  UINT8       Big[2000];

  CHECK (SNAP (&Runtime, u"SecureBoot", gVarGlobalGuid, BS_RT, "\x00"));
  CHECK (SNAP (
    &Runtime, u"db", mOtherGuid, NV_BS_RT | VAR_ATTR_TIME_AUTH_WRITE, "cert"
  ));
  CHECK (SNAP (&Runtime, u"BootOrder", gVarGlobalGuid, NV_BS_RT, "\x01\x00"));

  // Volatile variables are read-only at runtime and new ones can't be made.
  CHECK (
    VarRuntimeSet (&Runtime, u"SecureBoot", gVarGlobalGuid, BS_RT, 1, "\x01") ==
    VAR_WRITE_PROTECTED
  );
  CHECK (
    VarRuntimeSet (&Runtime, u"SecureBoot", gVarGlobalGuid, 0, 0, NULL) ==
    VAR_WRITE_PROTECTED
  );
  CHECK (
    VarRuntimeSet (&Runtime, u"NewVol", gVarGlobalGuid, BS_RT, 1, "x") ==
    VAR_INVALID_PARAMETER
  );
  // Authenticated writes, runtime access without boot service access, no
  // runtime access, unknown bits.
  CHECK (
    VarRuntimeSet (
      &Runtime, u"db", mOtherGuid, NV_BS_RT | VAR_ATTR_TIME_AUTH_WRITE, 1, "x"
    ) == VAR_INVALID_PARAMETER
  );
  CHECK (
    VarRuntimeSet (&Runtime, u"db", mOtherGuid, 0, 0, NULL) ==
    VAR_WRITE_PROTECTED
  );
  CHECK (
    VarRuntimeSet (
      &Runtime, u"X", mOtherGuid,
      VAR_ATTR_NON_VOLATILE | VAR_ATTR_RUNTIME_ACCESS, 1, "x"
    ) == VAR_INVALID_PARAMETER
  );
  CHECK (
    VarRuntimeSet (
      &Runtime, u"X", mOtherGuid,
      VAR_ATTR_NON_VOLATILE | VAR_ATTR_BOOTSERVICE_ACCESS, 1, "x"
    ) == VAR_INVALID_PARAMETER
  );
  CHECK (
    VarRuntimeSet (&Runtime, u"X", mOtherGuid, NV_BS_RT | 0x100, 1, "x") ==
    VAR_INVALID_PARAMETER
  );
  // The made-up variables are read-only.
  CHECK (
    VarRuntimeSet (&Runtime, u"VarToFile", gVarFileGuid, NV_BS_RT, 1, "x") ==
    VAR_WRITE_PROTECTED
  );
  // Data size without data, an empty name.
  CHECK (
    VarRuntimeSet (&Runtime, u"X", mOtherGuid, NV_BS_RT, 1, NULL) ==
    VAR_INVALID_PARAMETER
  );
  CHECK (
    VarRuntimeSet (&Runtime, u"", mOtherGuid, NV_BS_RT, 1, "x") ==
    VAR_INVALID_PARAMETER
  );

  // Attributes must match an existing variable's.
  CHECK (
    VarRuntimeSet (
      &Runtime, u"BootOrder", gVarGlobalGuid,
      NV_BS_RT | VAR_ATTR_HARDWARE_ERROR, 2, "\x02\x00"
    ) == VAR_INVALID_PARAMETER
  );
  CHECK (
    VarRuntimeSet (
      &Runtime, u"BootOrder", gVarGlobalGuid, NV_BS_RT, 4, "\x02\x00\x01\x00"
    ) == VAR_OK
  );
  Size = sizeof (Out);
  CHECK (
    Get (&Runtime, u"BootOrder", gVarGlobalGuid, &Attributes, Out, &Size) ==
    VAR_OK
  );
  CHECK (Size == 4 && memcmp (Out, "\x02\x00\x01\x00", 4) == 0);
  // Append.
  CHECK (
    VarRuntimeSet (
      &Runtime, u"BootOrder", gVarGlobalGuid,
      NV_BS_RT | VAR_ATTR_APPEND_WRITE, 2, "\x05\x00"
    ) == VAR_OK
  );
  Size = sizeof (Out);
  CHECK (
    Get (&Runtime, u"BootOrder", gVarGlobalGuid, NULL, Out, &Size) == VAR_OK
  );
  CHECK (Size == 6 && memcmp (Out, "\x02\x00\x01\x00\x05\x00", 6) == 0);
  // An empty append changes nothing.
  CHECK (
    VarRuntimeSet (
      &Runtime, u"BootOrder", gVarGlobalGuid,
      NV_BS_RT | VAR_ATTR_APPEND_WRITE, 0, NULL
    ) == VAR_OK
  );
  // Deleting with mismatched attributes, a missing variable, then for real.
  CHECK (
    VarRuntimeSet (
      &Runtime, u"BootOrder", gVarGlobalGuid,
      VAR_ATTR_NON_VOLATILE | VAR_ATTR_BOOTSERVICE_ACCESS |
        VAR_ATTR_RUNTIME_ACCESS | 0x200,
      0, NULL
    ) == VAR_INVALID_PARAMETER
  );
  CHECK (
    VarRuntimeSet (&Runtime, u"Nope", gVarGlobalGuid, 0, 0, NULL) ==
    VAR_NOT_FOUND
  );
  CHECK (
    VarRuntimeSet (&Runtime, u"BootOrder", gVarGlobalGuid, NV_BS_RT, 0, NULL) ==
    VAR_OK
  );
  Size = sizeof (Out);
  CHECK (
    Get (&Runtime, u"BootOrder", gVarGlobalGuid, NULL, Out, &Size) ==
    VAR_NOT_FOUND
  );
  CHECK (
    VarRuntimeSet (&Runtime, u"BootOrder", gVarGlobalGuid, 0, 0, NULL) ==
    VAR_NOT_FOUND
  );

  // The firmware's size limit counts the name and the data.
  memset (Big, 'b', sizeof (Big));
  Runtime.MaxVariableSize = 100;
  CHECK (
    VarRuntimeSet (&Runtime, u"Big", mOtherGuid, NV_BS_RT, 93, Big) ==
    VAR_INVALID_PARAMETER
  );
  CHECK (
    VarRuntimeSet (&Runtime, u"Big", mOtherGuid, NV_BS_RT, 92, Big) == VAR_OK
  );
  CHECK (
    VarRuntimeSet (
      &Runtime, u"Big", mOtherGuid, NV_BS_RT | VAR_ATTR_APPEND_WRITE, 1, Big
    ) == VAR_INVALID_PARAMETER
  );
}

STATIC VOID
TestFull (VOID)
{
  VAR_RUNTIME Runtime = Fresh (256);
  UINT8       Big[200];
  UINT8       Out[256];
  UINTN       Size;
  UINTN       Used;
  UINT64      Max;
  UINT64      Remaining;
  UINT64      MaxVariable;

  memset (Big, 'b', sizeof (Big));
  CHECK (
    VarRuntimeSet (&Runtime, u"A", mOtherGuid, NV_BS_RT, 100, Big) == VAR_OK
  );
  CHECK (
    VarRuntimeSet (&Runtime, u"B", mOtherGuid, NV_BS_RT, 60, Big) == VAR_OK
  );
  Used = Runtime.Store.Used;
  // A doesn't fit at 200 bytes and stays as it was.
  CHECK (
    VarRuntimeSet (&Runtime, u"A", mOtherGuid, NV_BS_RT, 200, Big) ==
    VAR_OUT_OF_RESOURCES
  );
  CHECK (Runtime.Store.Used == Used);
  Size = sizeof (Out);
  CHECK (Get (&Runtime, u"A", mOtherGuid, NULL, Out, &Size) == VAR_OK);
  CHECK (Size == 100);
  Size = sizeof (Out);
  CHECK (Get (&Runtime, u"B", mOtherGuid, NULL, Out, &Size) == VAR_OK);
  CHECK (Size == 60);
  CHECK (
    VarRuntimeSet (&Runtime, u"C", mOtherGuid, NV_BS_RT, 60, Big) ==
    VAR_OUT_OF_RESOURCES
  );
  CHECK (
    VarRuntimeQuery (&Runtime, NV_BS_RT, &Max, &Remaining, &MaxVariable) ==
    VAR_OK
  );
  CHECK (Max == 256 && Remaining == 256 - Used);
  CHECK (MaxVariable <= Remaining);
  CHECK (
    VarRuntimeQuery (
      &Runtime, VAR_ATTR_NON_VOLATILE | VAR_ATTR_BOOTSERVICE_ACCESS, &Max,
      &Remaining, &MaxVariable
    ) == VAR_INVALID_PARAMETER
  );
  CHECK (
    VarRuntimeQuery (
      &Runtime, NV_BS_RT | VAR_ATTR_HARDWARE_ERROR, &Max, &Remaining,
      &MaxVariable
    ) == VAR_UNSUPPORTED
  );
  // Deleting makes room. A's tombstone keeps only its name.
  CHECK (VarRuntimeSet (&Runtime, u"A", mOtherGuid, 0, 0, NULL) == VAR_OK);
  CHECK (Runtime.Store.Used < Used);
  CHECK (
    VarRuntimeSet (&Runtime, u"C", mOtherGuid, NV_BS_RT, 60, Big) == VAR_OK
  );
}

STATIC VOID
TestMirror (VOID)
{
  VAR_RUNTIME Runtime = Fresh (sizeof (mBytes));
  UINT8       Out[64];
  UINTN       Size;
  CHAR8       Names[256];

  // Boot-time writes the firmware took aren't dirty, so no file entries.
  CHECK (VarStoreMirror (
    &Runtime.Store, u"LoaderInfo", gVarLoaderGuid, BS_RT, 4, "x\0y\0"
  ));
  CHECK (VarStoreMirror (
    &Runtime.Store, u"BootNext", gVarGlobalGuid, NV_BS_RT, 2, "\x01\x00"
  ));
  CHECK (VarStoreMirror (
    &Runtime.Store, u"BsOnly", gVarGlobalGuid,
    VAR_ATTR_NON_VOLATILE | VAR_ATTR_BOOTSERVICE_ACCESS, 1, "z"
  ));
  CHECK (Enumerate (&Runtime, Names, sizeof (Names)) == 4);
  CHECK (strcmp (Names, "LoaderInfo,BootNext,RTStorageVolatile,VarToFile") == 0);
  CHECK (VarFileSize (&Runtime.Store) == VAR_FILE_HEADER_SIZE);
  // Rewrites and appends follow.
  CHECK (VarStoreMirror (
    &Runtime.Store, u"BootNext", gVarGlobalGuid, NV_BS_RT, 2, "\x02\x00"
  ));
  CHECK (VarStoreMirror (
    &Runtime.Store, u"BootNext", gVarGlobalGuid,
    NV_BS_RT | VAR_ATTR_APPEND_WRITE, 2, "\x03\x00"
  ));
  Size = sizeof (Out);
  CHECK (
    Get (&Runtime, u"BootNext", gVarGlobalGuid, NULL, Out, &Size) == VAR_OK
  );
  CHECK (Size == 4 && memcmp (Out, "\x02\x00\x03\x00", 4) == 0);
  // A deletion, and losing runtime access, take it out.
  CHECK (VarStoreMirror (
    &Runtime.Store, u"BootNext", gVarGlobalGuid, 0, 0, NULL
  ));
  CHECK (VarStoreMirror (
    &Runtime.Store, u"LoaderInfo", gVarLoaderGuid,
    VAR_ATTR_BOOTSERVICE_ACCESS, 1, "q"
  ));
  CHECK (Enumerate (&Runtime, Names, sizeof (Names)) == 2);
  CHECK (Runtime.Store.Used == 0);
}

STATIC VOID
TestFile (VOID)
{
  VAR_RUNTIME   Runtime = Fresh (sizeof (mBytes));
  UINT8         File[1024];
  UINTN         Size;
  UINT32        Attributes;
  VAR_FILE_INFO Info;
  VAR_RECORD    Record;
  UINTN         Offset;

  // Clean variables from the snapshot, then the OS's changes.
  CHECK (SNAP (&Runtime, u"Boot0001", gVarGlobalGuid, NV_BS_RT, "opt1"));
  CHECK (SNAP (&Runtime, u"Boot0002", gVarGlobalGuid, NV_BS_RT, "opt2"));
  CHECK (SNAP (&Runtime, u"LoaderInfo", gVarLoaderGuid, BS_RT, "sd"));
  CHECK (
    VarRuntimeSet (
      &Runtime, u"LoaderEntryOneShot", gVarLoaderGuid, NV_BS_RT,
      sizeof (u"arch.conf"), u"arch.conf"
    ) == VAR_OK
  );
  CHECK (
    VarRuntimeSet (&Runtime, u"Boot0002", gVarGlobalGuid, 0, 0, NULL) == VAR_OK
  );

  Size = 0;
  CHECK (
    Get (&Runtime, u"VarToFile", gVarFileGuid, &Attributes, NULL, &Size) ==
    VAR_BUFFER_TOO_SMALL
  );
  CHECK (Attributes == BS_RT);
  CHECK (Size == VarFileSize (&Runtime.Store));
  CHECK (Size <= sizeof (File));
  CHECK (Get (&Runtime, u"VarToFile", gVarFileGuid, NULL, File, &Size) == VAR_OK);
  CHECK (memcmp (File, VAR_FILE_MAGIC, 8) == 0);

  CHECK (VarFileCheck (File, Size, &Info));
  CHECK (Info.Id == 0x1122334455667788ull && Info.Generation == 3);
  CHECK (Info.Count == 2 && Info.Length == Size);
  Offset = VAR_FILE_HEADER_SIZE;
  CHECK (VarFileNext (File, &Info, &Offset, &Record));
  CHECK (Record.NameSize == sizeof (u"Boot0002"));
  CHECK (memcmp (Record.Name, u"Boot0002", Record.NameSize) == 0);
  CHECK (Record.Flags == VAR_FLAG_DELETED && Record.DataSize == 0);
  CHECK (Record.Attributes == NV_BS_RT);
  CHECK (VarFileAllowed (&Record));
  CHECK (VarFileNext (File, &Info, &Offset, &Record));
  CHECK (memcmp (Record.Name, u"LoaderEntryOneShot", Record.NameSize) == 0);
  CHECK (Record.Flags == 0 && Record.DataSize == sizeof (u"arch.conf"));
  CHECK (memcmp (Record.Data, u"arch.conf", Record.DataSize) == 0);
  CHECK (memcmp (Record.Guid, gVarLoaderGuid, 16) == 0);
  CHECK (VarFileAllowed (&Record));
  CHECK (!VarFileNext (File, &Info, &Offset, &Record));

  // A longer buffer is fine, as the read's is. Damage isn't.
  CHECK (VarFileCheck (File, sizeof (File), &Info));
  CHECK (!VarFileCheck (File, Size - 1, &Info));
  File[Size - 1] ^= 1;
  CHECK (!VarFileCheck (File, Size, &Info));
  File[Size - 1] ^= 1;
  File[0] = 'X';
  CHECK (!VarFileCheck (File, Size, &Info));
  File[0] = 'O';
  CHECK (VarFileCheck (File, Size, &Info));
  // A count that disagrees, with the CRC made right.
  File[28]++;
  {
    UINT32 Crc = VarCrc32 (File + 16, Size - 16);

    memcpy (File + 12, &Crc, 4);
  }
  CHECK (!VarFileCheck (File, Size, &Info));

  // An empty file is the header alone.
  Runtime = Fresh (sizeof (mBytes));
  CHECK (VarFileSize (&Runtime.Store) == VAR_FILE_HEADER_SIZE);
  VarFileWrite (&Runtime.Store, 7, 9, File);
  CHECK (VarFileCheck (File, VAR_FILE_HEADER_SIZE, &Info));
  CHECK (Info.Id == 7 && Info.Generation == 9 && Info.Count == 0);
}

// A record with the given fields, for VarFileAllowed.
STATIC BOOLEAN
Allowed (
  IN CONST UINT16 *Name,
  IN UINTN         NameSize,
  IN CONST UINT8  *Guid,
  IN UINT32        Attributes
)
{
  VAR_RECORD Record = {0};

  Record.Guid       = Guid;
  Record.Attributes = Attributes;
  Record.Name       = (CONST UINT8 *)Name;
  Record.NameSize   = (UINT32)NameSize;
  Record.Data       = (CONST UINT8 *)"x";
  Record.DataSize   = 1;
  return VarFileAllowed (&Record);
}

#define ALLOWED(Name, Guid, Attr) Allowed ((Name), sizeof (Name), (Guid), (Attr))

STATIC VOID
TestAllowed (VOID)
{
  CHECK (ALLOWED (u"Boot0001", gVarGlobalGuid, NV_BS_RT));
  CHECK (ALLOWED (u"Boot00AF", gVarGlobalGuid, NV_BS_RT));
  CHECK (!ALLOWED (u"Boot00af", gVarGlobalGuid, NV_BS_RT));
  CHECK (!ALLOWED (u"Boot001", gVarGlobalGuid, NV_BS_RT));
  CHECK (!ALLOWED (u"Boot00011", gVarGlobalGuid, NV_BS_RT));
  CHECK (!ALLOWED (u"Bost0001", gVarGlobalGuid, NV_BS_RT));
  CHECK (ALLOWED (u"BootOrder", gVarGlobalGuid, NV_BS_RT));
  CHECK (ALLOWED (u"BootNext", gVarGlobalGuid, NV_BS_RT));
  CHECK (!ALLOWED (u"BootCurrent", gVarGlobalGuid, NV_BS_RT));
  CHECK (!ALLOWED (u"PK", gVarGlobalGuid, NV_BS_RT));
  CHECK (!ALLOWED (u"OsIndications", gVarGlobalGuid, NV_BS_RT));
  CHECK (!ALLOWED (u"BootOrder", gVarLoaderGuid, NV_BS_RT));
  CHECK (!ALLOWED (u"BootOrder", gVarGlobalGuid, BS_RT));
  CHECK (!ALLOWED (
    u"BootOrder", gVarGlobalGuid, NV_BS_RT | VAR_ATTR_TIME_AUTH_WRITE
  ));
  CHECK (!ALLOWED (
    u"BootOrder", gVarGlobalGuid,
    VAR_ATTR_NON_VOLATILE | VAR_ATTR_BOOTSERVICE_ACCESS
  ));
  CHECK (ALLOWED (u"LoaderEntryOneShot", gVarLoaderGuid, NV_BS_RT));
  CHECK (ALLOWED (u"LoaderEntryDefault", gVarLoaderGuid, NV_BS_RT));
  CHECK (ALLOWED (u"LoaderConfigTimeout", gVarLoaderGuid, NV_BS_RT));
  CHECK (ALLOWED (u"LoaderConfigTimeoutOneShot", gVarLoaderGuid, NV_BS_RT));
  CHECK (!ALLOWED (u"LoaderDevicePartUUID", gVarLoaderGuid, NV_BS_RT));
  CHECK (!ALLOWED (u"LoaderEntryOneShot", gVarGlobalGuid, NV_BS_RT));
  CHECK (ALLOWED (u"FactoryResetRequest", gVarSystemdGuid, NV_BS_RT));
  CHECK (!ALLOWED (u"FactoryResetRequest", gVarLoaderGuid, NV_BS_RT));
  CHECK (!ALLOWED (u"Anything", mOtherGuid, NV_BS_RT));
}

int
main (VOID)
{
  TestCrc ();
  TestNames ();
  TestGet ();
  TestGetNext ();
  TestSet ();
  TestFull ();
  TestMirror ();
  TestFile ();
  TestAllowed ();
  printf ("VarStore: %zu checks, %zu failed\n", (size_t)mRun, (size_t)mFailed);
  return mFailed ? 1 : 0;
}

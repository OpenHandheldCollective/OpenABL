/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026-present Open Handheld Collective
 *   https://github.com/OpenHandheldCollective
 */

/**
  VarRt - EFI variables for the OS after ExitBootServices.

  Until ExitBootServices the four services pass calls to XBL's and mirror
  its writes into the store. After that XBL's return EFI_UNSUPPORTED, so
  these answer from the store and keep the OS's changes for VarToFile.

  The image has no base relocations and keeps no pointer to itself, so it
  survives SetVirtualAddressMap unconverted. XBL's services are never
  called after ExitBootServices. Linux runs it on its small EFI runtime
  stack, so frames stay small.
*/

#include "Base/OablBase.h"

#include <Uefi.h>

#include "Base/Memory.h"
#include "Core/VarStore.h"
#include "VarRt/VarRtSetup.h"

// The compiler emits calls to these, and nothing else is linked.

void *
memcpy (
  void       *Dst,
  const void *Src,
  size_t      N
)
{
  UINT8       *D = Dst;
  const UINT8 *S = Src;

  while (N--) {
    *D++ = *S++;
  }
  return Dst;
}

void *
memmove (
  void       *Dst,
  const void *Src,
  size_t      N
)
{
  UINT8       *D = Dst;
  const UINT8 *S = Src;

  if (D < S) {
    while (N--) {
      *D++ = *S++;
    }
  } else {
    while (N--) {
      D[N] = S[N];
    }
  }
  return Dst;
}

void *
memset (
  void  *Dst,
  int    Value,
  size_t N
)
{
  UINT8 *D = Dst;

  while (N--) {
    *D++ = (UINT8)Value;
  }
  return Dst;
}

int
memcmp (
  const void *A,
  const void *B,
  size_t      N
)
{
  const UINT8 *X = A;
  const UINT8 *Y = B;

  for (size_t Index = 0; Index < N; Index++) {
    if (X[Index] != Y[Index]) {
      return X[Index] < Y[Index] ? -1 : 1;
    }
  }
  return 0;
}

// The last VAR_NAME_MAX bytes hold the name the snapshot walk is at.
STATIC UINT8 mStore[VAR_RT_STORE_SIZE] __attribute__ ((aligned (8)));

STATIC struct {
  UINTN   Used;
  UINT64  FileId;
  UINT32  FileGeneration;
  UINT64  MaxVariableSize;
  BOOLEAN AtRuntime;
  // Only used before ExitBootServices.
  EFI_BOOT_SERVICES         *BootServices;
  EFI_GET_VARIABLE           GetVariable;
  EFI_GET_NEXT_VARIABLE_NAME GetNextVariableName;
  EFI_SET_VARIABLE           SetVariable;
  EFI_QUERY_VARIABLE_INFO    QueryVariableInfo;
} mState;

// The asm barrier makes the compiler compute the address at run time.
// A static initialiser holding it would need a base relocation.
STATIC UINT8 *
StoreBase (VOID)
{
  UINT8 *Base = mStore;

  __asm__ ("" : "+r"(Base));
  return Base;
}

STATIC CONST EFI_GUID mExitBootServicesGuid = {
  0x27abf055,
  0xb1b8,
  0x4c26,
  {0x80, 0x48, 0x74, 0x8f, 0x37, 0xba, 0xa2, 0xdf}};

// Built on each call so no pointer to mStore is stored in the image.
STATIC VAR_RUNTIME
Runtime (VOID)
{
  VAR_RUNTIME Runtime;

  Runtime.Store.Base      = StoreBase ();
  Runtime.Store.Capacity  = sizeof (mStore);
  Runtime.Store.Used      = mState.Used;
  Runtime.FileId          = mState.FileId;
  Runtime.FileGeneration  = mState.FileGeneration;
  Runtime.MaxVariableSize = mState.MaxVariableSize;
  return Runtime;
}

STATIC EFI_STATUS
Status (IN VAR_STATUS Result)
{
  switch (Result) {
    case VAR_OK:
      return EFI_SUCCESS;
    case VAR_NOT_FOUND:
      return EFI_NOT_FOUND;
    case VAR_BUFFER_TOO_SMALL:
      return EFI_BUFFER_TOO_SMALL;
    case VAR_INVALID_PARAMETER:
      return EFI_INVALID_PARAMETER;
    case VAR_WRITE_PROTECTED:
      return EFI_WRITE_PROTECTED;
    case VAR_OUT_OF_RESOURCES:
      return EFI_OUT_OF_RESOURCES;
    default:
      return EFI_UNSUPPORTED;
  }
}

STATIC EFI_STATUS EFIAPI
RtGetVariable (
  IN CHAR16    *Name,
  IN EFI_GUID  *Guid,
  OUT UINT32   *Attributes OPTIONAL,
  IN OUT UINTN *DataSize,
  OUT VOID     *Data OPTIONAL
)
{
  VAR_RUNTIME Store;

  // XBL answers, except for our own two variables.
  if (!mState.AtRuntime &&
      !(Name && Guid && VarRuntimeIsOwn (Name, (CONST UINT8 *)Guid))) {
    return mState.GetVariable (Name, Guid, Attributes, DataSize, Data);
  }
  Store = Runtime ();
  return Status (VarRuntimeGet (
    &Store, Name, (CONST UINT8 *)Guid, Attributes, DataSize, Data
  ));
}

STATIC EFI_STATUS EFIAPI
RtGetNextVariableName (
  IN OUT UINTN    *NameSize,
  IN OUT CHAR16   *Name,
  IN OUT EFI_GUID *Guid
)
{
  VAR_RUNTIME Store;

  if (!mState.AtRuntime) {
    return mState.GetNextVariableName (NameSize, Name, Guid);
  }
  Store = Runtime ();
  return Status (VarRuntimeGetNext (&Store, NameSize, Name, (UINT8 *)Guid));
}

STATIC EFI_STATUS EFIAPI
RtSetVariable (
  IN CHAR16   *Name,
  IN EFI_GUID *Guid,
  IN UINT32    Attributes,
  IN UINTN     DataSize,
  IN VOID     *Data
)
{
  VAR_RUNTIME Store;
  VAR_STATUS  Result;
  EFI_STATUS  Done;

  if (!mState.AtRuntime) {
    if (Name && Guid && VarRuntimeIsOwn (Name, (CONST UINT8 *)Guid)) {
      return EFI_WRITE_PROTECTED;
    }
    Done = mState.SetVariable (Name, Guid, Attributes, DataSize, Data);
    if (!EFI_ERROR (Done) && Name && Guid) {
      // Raised so an event's write can't land mid-update.
      EFI_TPL Old = mState.BootServices->RaiseTPL (TPL_HIGH_LEVEL);

      Store = Runtime ();
      VarStoreMirror (
        &Store.Store, Name, (CONST UINT8 *)Guid, Attributes, DataSize, Data
      );
      mState.Used = Store.Store.Used;
      mState.BootServices->RestoreTPL (Old);
    }
    return Done;
  }
  Store  = Runtime ();
  Result = VarRuntimeSet (
    &Store, Name, (CONST UINT8 *)Guid, Attributes, DataSize, Data
  );
  mState.Used = Store.Store.Used;
  return Status (Result);
}

STATIC EFI_STATUS EFIAPI
RtQueryVariableInfo (
  IN UINT32  Attributes,
  OUT UINT64 *MaximumStorage,
  OUT UINT64 *RemainingStorage,
  OUT UINT64 *MaximumVariableSize
)
{
  VAR_RUNTIME Store;

  if (!mState.AtRuntime) {
    return mState.QueryVariableInfo (
      Attributes, MaximumStorage, RemainingStorage, MaximumVariableSize
    );
  }
  Store = Runtime ();
  return Status (VarRuntimeQuery (
    &Store, Attributes, MaximumStorage, RemainingStorage, MaximumVariableSize
  ));
}

STATIC VOID EFIAPI
OnExitBootServices (
  IN EFI_EVENT Event,
  IN VOID     *Context
)
{
  mState.AtRuntime = TRUE;
}

// XBL's TrustZone buffer is 128 KiB for request and reply together, and it
// returns EFI_OUT_OF_RESOURCES for a bigger DataSize, so read at most half.
#define VAR_RT_READ_MAX  ((UINTN)64 << 10)

// Zero GUID and data for ClearXblNameRoom's delete.
STATIC UINT8 mZeros[VAR_NAME_MAX + 16];

// XBL copies only the name into its TrustZone buffer, and some TrustZone
// versions abort on the stale bytes left after it. Deleting the
// nonexistent "Z" under the zero GUID with zeros as data clears that room,
// which starts at byte 40 of XBL's buffer.
STATIC VOID
ClearXblNameRoom (VOID)
{
  STATIC CONST CHAR16 Z[] = L"Z";

  (VOID)mState.SetVariable (
    (CHAR16 *)Z, (EFI_GUID *)mZeros, 0, VAR_NAME_MAX, mZeros
  );
}

// Calls XBL's GetNextVariableName with just the room Name needs, growing it
// on EFI_BUFFER_TOO_SMALL, as some TrustZone versions abort when offered more.
// On EFI_ABORTED it clears the name room and tries once more.
STATIC EFI_STATUS
NextName (
  IN OUT CHAR16   *Name,
  IN OUT EFI_GUID *Guid
)
{
  UINTN      Room    = VarNameSize (Name, VAR_NAME_MAX);
  BOOLEAN    Cleared = FALSE;
  EFI_STATUS Status  = EFI_ABORTED;
  EFI_GUID   From;

  memcpy (&From, Guid, sizeof (From));
  for (UINTN Try = 0; Try < 4; Try++) {
    UINTN Size = Room;

    // XBL can overwrite the GUID before answering EFI_BUFFER_TOO_SMALL,
    // so each try restores it.
    memcpy (Guid, &From, sizeof (From));
    Status = mState.GetNextVariableName (&Size, Name, Guid);
    if (Status == EFI_BUFFER_TOO_SMALL && Size > Room && Size <= VAR_NAME_MAX) {
      Room = Size;
      continue;
    }
    if (Status == EFI_ABORTED && !Cleared) {
      ClearXblNameRoom ();
      Cleared = TRUE;
      continue;
    }
    break;
  }
  return Status;
}

// Copies XBL's runtime-access variables into the store, reading each
// straight into its record.
STATIC EFI_STATUS
Snapshot (IN OUT VAR_RT_SETUP *Setup)
{
  VAR_STORE  Store;
  CHAR16    *Name;
  EFI_GUID   Guid;
  EFI_STATUS Result;

  Store.Base     = StoreBase ();
  Store.Capacity = sizeof (mStore) - VAR_NAME_MAX;
  Store.Used     = 0;
  Name           = (CHAR16 *)(Store.Base + Store.Capacity);
  // An empty name starts the walk, and the GUID isn't read then.
  memset (Name, 0, VAR_NAME_MAX);
  memset (&Guid, 0, sizeof (Guid));
  for (;;) {
    UINTN  NameSize;
    UINTN  Free;
    UINTN  Room;
    UINTN  DataSize;
    UINT8 *Data;
    UINT32 Attributes;

    Result = NextName (Name, &Guid);
    if (Result == EFI_NOT_FOUND) {
      break;
    }
    // A name too long for the room ends the walk.
    if (EFI_ERROR (Result)) {
      return Result;
    }
    Setup->Names++;
    NameSize = VarNameSize (Name, VAR_NAME_MAX);
    if (NameSize < 4) {
      return EFI_DEVICE_ERROR;
    }
    if (CompareMem (&Guid, gVarFileGuid, 16) == 0) {
      continue;
    }
    Free = Store.Capacity - Store.Used;
    if (Free < VAR_RECORD_HEADER_SIZE + NameSize + 8) {
      return EFI_OUT_OF_RESOURCES;
    }
    Data = Store.Base + Store.Used + VAR_RECORD_HEADER_SIZE + NameSize;
    Room = Free - VAR_RECORD_HEADER_SIZE - NameSize;
    // Ask for the size first so TrustZone is never offered a bigger buffer
    // than the data needs.
    DataSize = 0;
    Result   = mState.GetVariable (Name, &Guid, &Attributes, &DataSize, Data);
    if (Result == EFI_BUFFER_TOO_SMALL) {
      if (DataSize > Room) {
        return EFI_OUT_OF_RESOURCES;
      }
      if (DataSize > VAR_RT_READ_MAX) {
        // Too big for XBL to return in one call.
        Setup->Unreadable++;
        continue;
      }
      Result = mState.GetVariable (Name, &Guid, &Attributes, &DataSize, Data);
    }
    if (EFI_ERROR (Result)) {
      Setup->Unreadable++;
      continue;
    }
    if (!(Attributes & EFI_VARIABLE_RUNTIME_ACCESS) || DataSize == 0) {
      continue;
    }
    if (!VarStoreAdd (
          &Store, Name, NameSize, (CONST UINT8 *)&Guid, Attributes, Data,
          DataSize, 0
        )) {
      return EFI_OUT_OF_RESOURCES;
    }
    Setup->Variables++;
  }
  mState.Used = Store.Used;
  return EFI_SUCCESS;
}

EFI_STATUS EFIAPI
VarRtEntry (IN OUT VAR_RT_SETUP *Setup)
{
  EFI_RUNTIME_SERVICES *Rt;
  EFI_EVENT             Event;
  EFI_STATUS            Result;
  UINT64                Max;
  UINT64                Remaining;
  UINT64                MaxVariable;

  if (!Setup || Setup->Version != VAR_RT_SETUP_VERSION) {
    return EFI_INCOMPATIBLE_VERSION;
  }
  Rt = Setup->RuntimeServices;
  // Already ours, and passing calls through would loop forever.
  if (Rt->GetVariable == RtGetVariable) {
    return EFI_ALREADY_STARTED;
  }
  mState.BootServices        = Setup->BootServices;
  mState.GetVariable         = Rt->GetVariable;
  mState.GetNextVariableName = Rt->GetNextVariableName;
  mState.SetVariable         = Rt->SetVariable;
  mState.QueryVariableInfo   = Rt->QueryVariableInfo;
  mState.FileId              = Setup->FileId;
  mState.FileGeneration      = Setup->FileGeneration;
  Setup->Names               = 0;
  Setup->Variables           = 0;
  Setup->Unreadable          = 0;
  Result                     = Snapshot (Setup);
  if (EFI_ERROR (Result)) {
    return Result;
  }
  // Use XBL's per-variable limit so what the OS sets still fits there later.
  MaxVariable = 0;
  if (EFI_ERROR (mState.QueryVariableInfo (
        EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS |
          EFI_VARIABLE_RUNTIME_ACCESS,
        &Max, &Remaining, &MaxVariable
      )) ||
      MaxVariable == 0) {
    MaxVariable = 0x2000;
  }
  if (MaxVariable > sizeof (mStore) / 4) {
    MaxVariable = sizeof (mStore) / 4;
  }
  mState.MaxVariableSize = MaxVariable;
  Result                 = Setup->BootServices->CreateEventEx (
    EVT_NOTIFY_SIGNAL, TPL_CALLBACK, OnExitBootServices, NULL,
    &mExitBootServicesGuid, &Event
  );
  if (EFI_ERROR (Result)) {
    return Result;
  }
  Setup->GetVariable         = RtGetVariable;
  Setup->GetNextVariableName = RtGetNextVariableName;
  Setup->SetVariable         = RtSetVariable;
  Setup->QueryVariableInfo   = RtQueryVariableInfo;
  Setup->StoreUsed           = mState.Used;
  Setup->StoreSize           = sizeof (mStore);
  Setup->MaxVariableSize     = MaxVariable;
  return EFI_SUCCESS;
}

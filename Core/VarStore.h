/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026-present Open Handheld Collective
 *   https://github.com/OpenHandheldCollective
 */

/**
  VarStore - the runtime variable store and the file its changes go to.

  XBL's variable services stop at ExitBootServices, and its store on UFS
  is out of the OS's reach. The runtime driver, VarRt, answers the
  variable services from a RAM copy instead and marks the OS's changes
  dirty. The OS saves them to the ESP and OpenABL writes them into XBL's
  store at the next boot, as U-Boot's file-backed store does. Two
  variables carry this, both under vendor b2ac5fc9-92b7-4acd-aeac-11e818c3130c:

  - RTStorageVolatile names the file, relative to the ESP.
  - VarToFile is the file's content, made on each read. It holds the dirty
    non-volatile variables, deletions included.

  A record, in the store and in the file, is 8-byte aligned:

     0  UINT8  Guid[16]
    16  UINT32 Attributes
    20  UINT32 NameSize     bytes of the UCS-2 name, its terminator included
    24  UINT32 DataSize
    28  UINT32 Flags        VAR_FLAG_*
    32  the name, then the data, then zeros up to a multiple of 8

  The file:

     0  CHAR8  Magic[8]     "OABLVAR1"
     8  UINT32 Length       of the whole file
    12  UINT32 Crc32        IEEE 802.3 CRC-32 of bytes 16 to Length
    16  UINT64 Id           the device's, kept in misc (SETTINGS_FLAG_VAR_FILE)
    24  UINT32 Generation   one more each time OpenABL applies a file
    28  UINT32 Count        records
    32  the records, with only VAR_FLAG_DELETED in Flags

  OpenABL applies a file only if its Id and Generation match what it
  published at the last boot, so a stale file or another device's changes
  nothing. Only the variables VarFileAllowed lists get applied.

  No UEFI calls and no allocation, so it runs at runtime and on the host.
  Names are UCS-2, read byte by byte, so they need no alignment.
*/

#ifndef __CORE_VAR_STORE_H__
#define __CORE_VAR_STORE_H__

#include "Base/OablBase.h"

// EFI_VARIABLE_* from UEFI section 8.2.
#define VAR_ATTR_NON_VOLATILE       0x01u
#define VAR_ATTR_BOOTSERVICE_ACCESS 0x02u
#define VAR_ATTR_RUNTIME_ACCESS     0x04u
#define VAR_ATTR_HARDWARE_ERROR     0x08u
#define VAR_ATTR_AUTH_WRITE         0x10u
#define VAR_ATTR_TIME_AUTH_WRITE    0x20u
#define VAR_ATTR_APPEND_WRITE       0x40u
#define VAR_ATTR_ENHANCED_AUTH      0x80u
#define VAR_ATTR_AUTH                                                          \
  (VAR_ATTR_AUTH_WRITE | VAR_ATTR_TIME_AUTH_WRITE | VAR_ATTR_ENHANCED_AUTH)
#define VAR_ATTR_NV_BS_RT                                                      \
  (VAR_ATTR_NON_VOLATILE | VAR_ATTR_BOOTSERVICE_ACCESS |                       \
   VAR_ATTR_RUNTIME_ACCESS)
#define VAR_ATTR_BS_RT (VAR_ATTR_BOOTSERVICE_ACCESS | VAR_ATTR_RUNTIME_ACCESS)

// Record flags.
#define VAR_FLAG_DELETED 0x1u  // deleted at runtime, a tombstone for the file
#define VAR_FLAG_DIRTY   0x2u  // changed at runtime, so it goes in the file

#define VAR_RECORD_HEADER_SIZE 32
#define VAR_FILE_HEADER_SIZE   32
#define VAR_FILE_MAGIC         "OABLVAR1"

// The file's name relative to the ESP. RTStorageVolatile gives it with '/'
// and OpenABL opens it with '\'.
#define VAR_FILE_NAME  "openabl/efivars.bin"
#define VAR_FILE_PATH  "\\openabl\\efivars.bin"
// Largest file OpenABL reads.
#define VAR_FILE_LIMIT ((UINTN)1 << 20)

// Longest name the snapshot takes, in bytes with the terminator.
#define VAR_NAME_MAX 1024

// EFI_STATUS values the services return, as results the caller maps.
typedef enum {
  VAR_OK,
  VAR_NOT_FOUND,
  VAR_BUFFER_TOO_SMALL,
  VAR_INVALID_PARAMETER,
  VAR_WRITE_PROTECTED,
  VAR_OUT_OF_RESOURCES,
  VAR_UNSUPPORTED,
} VAR_STATUS;

// Vendor GUIDs.
extern CONST UINT8 gVarGlobalGuid[16];   // EFI_GLOBAL_VARIABLE
extern CONST UINT8 gVarLoaderGuid[16];   // systemd's Boot Loader Interface
extern CONST UINT8 gVarSystemdGuid[16];  // systemd's own
// Set under gVarFileGuid when the runtime driver didn't start, for the OS.
#define VAR_START_ERROR_NAME L"OpenABLVarRtError"

extern CONST UINT8 gVarFileGuid[16];     // RTStorageVolatile and VarToFile

// Used bytes of records in Capacity bytes at Base, which is 8-aligned.
typedef struct {
  UINT8 *Base;
  UINTN  Capacity;
  UINTN  Used;
} VAR_STORE;

// A record as found in a store or a file. Pointers are into its bytes.
typedef struct {
  CONST UINT8 *Guid;
  UINT32       Attributes;
  CONST UINT8 *Name;  // UCS-2, NameSize bytes with the terminator
  UINT32       NameSize;
  CONST UINT8 *Data;
  UINT32       DataSize;
  UINT32       Flags;
} VAR_RECORD;

// Bytes a record takes.
UINTN
VarRecordSize (
  IN UINTN NameSize,
  IN UINTN DataSize
);

// Bytes of the UCS-2 Name with its terminator if it ends within Max bytes,
// else 0.
UINTN
VarNameSize (
  IN CONST VOID *Name,
  IN UINTN       Max
);

// Store

// The record at Offset, or FALSE at the end. A bad record ends the walk.
BOOLEAN
VarStoreAt (
  IN CONST VAR_STORE *Store,
  IN UINTN            Offset,
  OUT VAR_RECORD     *Record,
  OUT UINTN          *Next
);

// Finds a variable's record, tombstones included. *Offset gets where it is.
BOOLEAN
VarStoreFind (
  IN CONST VAR_STORE *Store,
  IN CONST VOID      *Name,
  IN UINTN            NameSize,
  IN CONST UINT8     *Guid,
  OUT UINTN          *Offset,
  OUT VAR_RECORD     *Record
);

// Adds a record at the end. Fails if it doesn't fit. Data may lie in the
// free space the record goes to.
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
);

// Mirrors a SetVariable the firmware accepted while boot services run. The
// store follows it without marking anything dirty. A variable without
// runtime access leaves the store. FALSE if it didn't fit.
BOOLEAN
VarStoreMirror (
  IN OUT VAR_STORE *Store,
  IN CONST VOID    *Name,
  IN CONST UINT8   *Guid,
  IN UINT32         Attributes,
  IN UINTN          DataSize,
  IN CONST VOID    *Data
);

// Runtime services

// The store and what the services report after ExitBootServices.
typedef struct {
  VAR_STORE Store;
  // The file's Id and Generation, for VarToFile.
  UINT64 FileId;
  UINT32 FileGeneration;
  // Largest name plus data one variable may have, the firmware's limit.
  UINT64 MaxVariableSize;
} VAR_RUNTIME;

// GetVariable. Attributes may be NULL.
VAR_STATUS
VarRuntimeGet (
  IN CONST VAR_RUNTIME *Runtime,
  IN CONST VOID        *Name,
  IN CONST UINT8       *Guid,
  OUT UINT32           *Attributes OPTIONAL,
  IN OUT UINTN         *DataSize,
  OUT VOID             *Data OPTIONAL
);

// GetNextVariableName. Gives the store's variables in order, then
// RTStorageVolatile and VarToFile.
VAR_STATUS
VarRuntimeGetNext (
  IN CONST VAR_RUNTIME *Runtime,
  IN OUT UINTN         *NameSize,
  IN OUT VOID          *Name,
  IN OUT UINT8         *Guid
);

// SetVariable after ExitBootServices, answered as edk2's variable driver
// does. Only non-volatile variables with boot service and runtime access
// can change, with no authenticated writes. Changes are dirty.
VAR_STATUS
VarRuntimeSet (
  IN OUT VAR_RUNTIME *Runtime,
  IN CONST VOID      *Name,
  IN CONST UINT8     *Guid,
  IN UINT32           Attributes,
  IN UINTN            DataSize,
  IN CONST VOID      *Data OPTIONAL
);

// QueryVariableInfo after ExitBootServices, from the store's room.
VAR_STATUS
VarRuntimeQuery (
  IN CONST VAR_RUNTIME *Runtime,
  IN UINT32             Attributes,
  OUT UINT64           *MaximumStorage,
  OUT UINT64           *RemainingStorage,
  OUT UINT64           *MaximumVariableSize
);

// TRUE for RTStorageVolatile and VarToFile, which VarRuntimeGet makes up.
BOOLEAN
VarRuntimeIsOwn (
  IN CONST VOID  *Name,
  IN CONST UINT8 *Guid
);

// File

// Bytes VarToFile has for Store.
UINTN
VarFileSize (IN CONST VAR_STORE *Store);

// Writes VarToFile for Store to Out, VarFileSize bytes.
VOID
VarFileWrite (
  IN CONST VAR_STORE *Store,
  IN UINT64           Id,
  IN UINT32           Generation,
  OUT UINT8          *Out
);

typedef struct {
  UINT64 Id;
  UINT32 Generation;
  UINT32 Count;
  UINTN  Length;
} VAR_FILE_INFO;

// Checks a file's magic, length, CRC and every record. Size may run past
// Length.
BOOLEAN
VarFileCheck (
  IN CONST UINT8    *Bytes,
  IN UINTN           Size,
  OUT VAR_FILE_INFO *Info
);

// The record at *Offset of a checked file, moving *Offset on. It starts at
// VAR_FILE_HEADER_SIZE. FALSE at the end.
BOOLEAN
VarFileNext (
  IN CONST UINT8         *Bytes,
  IN CONST VAR_FILE_INFO *Info,
  IN OUT UINTN           *Offset,
  OUT VAR_RECORD         *Record
);

// TRUE if OpenABL writes this record into XBL's store at boot. It must be
// non-volatile with boot service and runtime access, not authenticated, and
// Boot####, BootOrder, BootNext, systemd's LoaderEntryOneShot,
// LoaderEntryDefault, LoaderConfigTimeout, LoaderConfigTimeoutOneShot or
// FactoryResetRequest.
BOOLEAN
VarFileAllowed (IN CONST VAR_RECORD *Record);

// The IEEE 802.3 CRC-32, as the file uses it.
UINT32
VarCrc32 (
  IN CONST UINT8 *Bytes,
  IN UINTN        Size
);

#endif

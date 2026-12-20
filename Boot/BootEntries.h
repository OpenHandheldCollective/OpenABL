/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026-present Open Handheld Collective
 *   https://github.com/OpenHandheldCollective
 */

/**
  BootEntries - finds what each filesystem offers to boot.

  Every FAT filesystem is searched for Boot Loader Specification entries and
  UKIs (sorted as systemd-boot sorts them), loader.conf, and the default
  file \EFI\BOOT\BOOTAA64.EFI, in one pass. The scan is shared: the menu
  timeout, Boot entries and the boot itself all read it, and a drive is
  read again only after BootEntriesForget or when its media changes.
*/

#ifndef __BOOT_BOOT_ENTRIES_H__
#define __BOOT_BOOT_ENTRIES_H__

#include "Base/OablBase.h"

#include "Efi/Efi.h"

#include "Base/Buffer.h"
#include "Base/Text.h"
#include "Core/Bls.h"
#include "Core/BootEntry.h"
#include "Efi/DefaultFiles.h"

// One filesystem and its boot entries. Owns all its members.
typedef struct _BOOT_ENTRIES_VOLUME {
  EFI_HANDLE Fs;
  // Device path of the partition, or of the whole disk.
  OABL_BUFFER Dev;
  // Volume label, or "drive N" if there is none.
  CHAR8  *Name;
  BOOLEAN Removable;
  // GPT partition GUID in LoaderDevicePartUUID format, or NULL.
  CHAR8 *PartUuid;
  // GPT partition name, such as "ROCKNIX", or NULL.
  CHAR8 *PartName;
  // The default file, \EFI\BOOT\BOOTAA64.EFI or BOOTARM.EFI. Its Path is
  // NULL if there is none.
  DEFAULT_FILE DefaultFile;
  // loader.conf's default pattern, or NULL.
  CHAR8 *LoaderDefault;
  // loader.conf's timeout, if it has a valid one.
  BOOLEAN  HasTimeout;
  BLS_MENU TimeoutMenu;
  UINT32   TimeoutSeconds;
  // The media id when scanned, to see the media change.
  BOOLEAN HasMediaId;
  UINT32  MediaId;
  // Entries in boot order: the default first, then menu order, with
  // entries that have no tries left at the end.
  BOOT_ENTRY_LIST Entries;
} BOOT_ENTRIES_VOLUME;

typedef struct _BOOT_ENTRIES_VOLUMES
  OABL_VEC (BOOT_ENTRIES_VOLUME) BOOT_ENTRIES_VOLUMES;

// Returns "removable drive" or "internal drive".
CONST CHAR8 *
BootEntriesVolumeKind (IN CONST BOOT_ENTRIES_VOLUME *V);

// Returns the volume's menu name, such as "Linux (removable drive)".
// Caller frees the result.
CHAR8 *
BootEntriesVolumeDescribe (IN CONST BOOT_ENTRIES_VOLUME *V);

VOID
BootEntriesVolumeFree (IN OUT BOOT_ENTRIES_VOLUME *V);

VOID
BootEntriesVolumesFree (IN OUT BOOT_ENTRIES_VOLUMES *Volumes);

// Gets the scan of Drives, in that order, into Out, scanning only the
// drives the shared scan doesn't hold yet. Drives without a device path are
// left out. Out holds copies whose members the shared scan owns: booting
// may update an entry through them (boot counting), and they stay valid
// until a later BootEntriesScan scans a drive again. Free Out with VecFree,
// never BootEntriesVolumesFree.
VOID
BootEntriesScan (
  IN CONST EFI_HANDLE      *Drives,
  IN UINTN                  Count,
  OUT BOOT_ENTRIES_VOLUMES *Out
);

// BootEntriesScan of every filesystem, removable media first and firmware
// order within each group.
VOID
BootEntriesScanAll (OUT BOOT_ENTRIES_VOLUMES *Out);

// Marks the shared scan out of date, as after the drives may have been
// written. The next BootEntriesScan reads every drive again.
VOID
BootEntriesForget (VOID);

// Entry Entry of drive Volume.
typedef struct _BOOT_ENTRIES_REF {
  UINTN Volume;
  UINTN Entry;
} BOOT_ENTRIES_REF;

typedef struct _BOOT_ENTRIES_REFS
  OABL_VEC (BOOT_ENTRIES_REF) BOOT_ENTRIES_REFS;

// Returns TRUE if drives A and B of Volumes are partitions of one disk. A
// drive with no HD() node is a disk of its own.
BOOLEAN
BootEntriesSameDisk (
  IN CONST BOOT_ENTRIES_VOLUME *Volumes,
  IN UINTN                      A,
  IN UINTN                      B
);

// Returns TRUE if drive Index is the first of its disk in Volumes.
BOOLEAN
BootEntriesDiskStart (
  IN CONST BOOT_ENTRIES_VOLUME *Volumes,
  IN UINTN                      Index
);

// Appends the entries of the disk that starts at drive Disk, in boot order:
// the Type #1 entries and UKIs of all its partitions ranked together, the
// default first (by the first loader.conf on the disk that names one). So
// A/B entries on separate partitions boot as one list, as systemd-boot sees
// them.
VOID
BootEntriesDiskOrder (
  IN CONST BOOT_ENTRIES_VOLUME *Volumes,
  IN UINTN                      Count,
  IN UINTN                      Disk,
  IN OUT BOOT_ENTRIES_REFS     *Out
);

#endif

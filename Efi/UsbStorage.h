/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026-present Open Handheld Collective
 *   https://github.com/OpenHandheldCollective
 */

/**
  UsbStorage - internal storage's userdata partition, or the whole SD card,
  as a USB drive.

  Runs a USB mass storage gadget (Bulk-Only Transport, SCSI commands) over
  XBL's USB device protocol, the one fastboot uses, and serves reads and
  writes from the drive's block device. Fastboot's gadget must be paused
  first (OPENABL_MENU_ACTION_GADGET_PAUSE) and resumed after UsbStorageStop.

  Each command runs to its end within one UsbStoragePoll, so stopping
  between polls never cuts a write in half. Log lines start with "ums: ".
*/

#ifndef __EFI_USB_STORAGE_H__
#define __EFI_USB_STORAGE_H__

#include "Base/OablBase.h"

#include "Efi/Efi.h"
#include "Efi/Serial.h"

typedef struct _USB_STORAGE_STATUS {
  // A computer has the gadget configured.
  BOOLEAN Connected;
  // The computer ejected the drive (START STOP UNIT with eject), and the
  // writes before it are flushed.
  BOOLEAN Ejected;
  // Size of the drive in bytes.
  UINT64 Bytes;
} USB_STORAGE_STATUS;

// LUN n of internal storage, whole, is USB_STORAGE_LUN0 + n.
typedef enum {
  USB_STORAGE_USERDATA, // userdata on internal storage
  USB_STORAGE_SD_CARD,  // the SD card, whole
  USB_STORAGE_LUN0,
} USB_STORAGE_TARGET;

// Fills Bytes (Max long) with the sizes of internal storage's LUNs: its
// writable raw disks, in firmware order. Returns how many there are, at
// most Max.
UINTN
UsbStorageLuns (
  OUT UINT64 *Bytes,
  IN UINTN    Max
);

// Returns TRUE if Target is there and XBL has the USB device protocol, so
// UsbStorageStart can be tried.
BOOLEAN
UsbStorageAvailable (IN USB_STORAGE_TARGET Target);

// Takes Target away from the firmware's file systems and starts the
// gadget. Fastboot's gadget must be paused. On failure nothing is left
// running and the drive is connected again.
EFI_STATUS
UsbStorageStart (
  IN USB_STORAGE_TARGET Target,
  IN LOG_SINK           Log
);

// Returns TRUE between a successful UsbStorageStart and UsbStorageStop.
BOOLEAN
UsbStorageActive (VOID);

// Serves one USB event, running at most one SCSI command. Call it often
// while active. Returns TRUE if there was an event, so the caller can keep
// polling while the computer is busy with the drive.
BOOLEAN
UsbStoragePoll (VOID);

VOID
UsbStorageGetStatus (OUT USB_STORAGE_STATUS *Status);

// Stops the gadget, flushes the drive and gives it back to the firmware's
// file systems. Fastboot's gadget can be resumed afterwards. Does nothing
// when not active.
VOID
UsbStorageStop (VOID);

#endif

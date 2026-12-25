/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026-present Open Handheld Collective
 *   https://github.com/OpenHandheldCollective
 */

/**
  RamTraining - wipes XBL's saved RAM training.
*/

#include "Efi/RamTraining.h"

#include "Base/Memory.h"
#include "Base/Print.h"
#include "Efi/Uninstall.h"

// 1 or 2 MiB on the devices checked.
#define DDR_LIMIT ((UINT64)16 << 20)

EFI_STATUS
RamTrainingClear (IN LOG_SINK Log)
{
  UNINSTALL_PARTITION Ddr   = {0};
  UINTN               Count = UninstallFindPartition ("ddr", &Ddr);
  UINT64              Bytes;
  UINT8              *Zeros;
  EFI_STATUS          Status;

  if (Count != 1 || !Ddr.BlockIo) {
    LogPrint (Log, "ram training: %llu ddr partitions", (UINT64)Count);
    return EFI_NOT_FOUND;
  }
  Bytes = UninstallPartitionBytes (&Ddr);
  if (Bytes == 0 || Bytes > DDR_LIMIT) {
    LogPrint (Log, "ram training: ddr has %llu bytes", Bytes);
    return EFI_BAD_BUFFER_SIZE;
  }
  Zeros = AllocateZeroPool ((UINTN)Bytes);
  if (!Zeros) {
    return EFI_OUT_OF_RESOURCES;
  }
  Status = UninstallWriteChecked (&Ddr, Zeros, (UINTN)Bytes);
  FreePool (Zeros);
  LogPrint (
    Log, "ram training: %llu bytes of ddr cleared and read back: %s", Bytes,
    StatusText (Status, (CHAR8[STATUS_TEXT_SIZE]){0})
  );
  return Status;
}

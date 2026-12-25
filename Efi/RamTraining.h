/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026-present Open Handheld Collective
 *   https://github.com/OpenHandheldCollective
 */

/**
  RamTraining - wipes XBL's saved RAM training.

  XBL keeps it in the ddr partition and trains again on the next boot if
  the checksum is wrong.
*/

#ifndef __EFI_RAM_TRAINING_H__
#define __EFI_RAM_TRAINING_H__

#include "Base/OablBase.h"

#include "Efi/Efi.h"
#include "Efi/Serial.h"

// Zeroes ddr and reads it back. EFI_NOT_FOUND unless there is exactly one.
EFI_STATUS
RamTrainingClear (IN LOG_SINK Log);

#endif

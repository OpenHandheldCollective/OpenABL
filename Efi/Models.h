/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026-present Open Handheld Collective
 *   https://github.com/OpenHandheldCollective
 */

/**
  Models - scanning the boot drives for device models.

  A drive's models come from the .dtb files in \boot\grub (GRUB-based
  images), \dtbs, \dtbs\qcom, \dtb and \dtb\qcom (dtbloader,
  distributions, U-Boot), and from the .dtb and .dtbauto sections of the
  UKIs in \EFI\Linux.
*/

#ifndef __EFI_MODELS_H__
#define __EFI_MODELS_H__

#include "Base/OablBase.h"

#include "Efi/Efi.h"

#include "Base/Buffer.h"
#include "Core/DeviceTree.h"
#include "Efi/Serial.h"

// A model name, its panel rotation in degrees (if the devicetree has one), and
// its optional UART handheld gamepad configuration.
typedef struct _SCANNED_MODEL {
  CHAR8     *Name;
  BOOLEAN    HasRotation;
  UINT16     Rotation;
  BOOLEAN    HasGamepad;
  DT_GAMEPAD Gamepad;
} SCANNED_MODEL;

typedef struct _SCANNED_MODELS OABL_VEC (SCANNED_MODEL) SCANNED_MODELS;

VOID
ModelsFree (IN OUT SCANNED_MODELS *Models);

// Reads the devicetree for Model on Fs: the first matching .dtb file in
// those folders, else the first matching UKI section. Others are only read
// as far as their root's model.
// FALSE if there is none. Caller frees Out with BufferFree.
BOOLEAN
ModelsDevicetreeFor (
  IN EFI_HANDLE    Fs,
  IN CONST CHAR8  *Model,
  OUT OABL_BUFFER *Out
);

// Adds models for the running SoC (by Core/Soc's compatibles) found on
// Drives to Out, which starts empty, and sorts them by name. SoCs without
// compatibles show all models. When drives share a model, the first drive's
// devicetree wins. A file is read whole only for a new model of this SoC;
// the rest are only read as far as their root's model and compatible.
// Logs one line per folder that had any. Free Out with ModelsFree.
VOID
ModelsScan (
  IN CONST EFI_HANDLE   *Drives,
  IN UINTN               Count,
  IN LOG_SINK            Log,
  IN OUT SCANNED_MODELS *Out
);

#endif

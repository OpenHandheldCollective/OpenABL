/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026-present Open Handheld Collective
 *   https://github.com/OpenHandheldCollective
 */

/**
  VarRtSetup - how OpenABL starts the runtime variable driver.

  Scripts/flatpe.py embeds the driver as a VAR_RT_IMAGE_HEADER followed by
  the image. Efi/RtVars.c copies it into runtime code pages, zeroes the
  rest of ImageSize and calls the entry once, before boot services end.
*/

#ifndef __VAR_RT_SETUP_H__
#define __VAR_RT_SETUP_H__

#include "Base/OablBase.h"

#include <Uefi.h>

#define VAR_RT_IMAGE_MAGIC "OABLVRT1"

typedef struct {
  CHAR8  Magic[8];
  // Of the entry point, from the image's start.
  UINT32 EntryOffset;
  // Bytes the image takes once copied, the zeros after its data included.
  UINT32 ImageSize;
} VAR_RT_IMAGE_HEADER;

#define VAR_RT_SETUP_VERSION 2

// The variable store's room in the image.
#define VAR_RT_STORE_SIZE ((UINTN)256 << 10)

typedef struct {
  UINT32 Version;
  // In: XBL's services, which VarRt calls until ExitBootServices, and the
  // file's Id and Generation for VarToFile.
  EFI_BOOT_SERVICES    *BootServices;
  EFI_RUNTIME_SERVICES *RuntimeServices;
  UINT64                FileId;
  UINT32                FileGeneration;
  // Out: VarRt's services, for the runtime services table.
  EFI_GET_VARIABLE           GetVariable;
  EFI_GET_NEXT_VARIABLE_NAME GetNextVariableName;
  EFI_SET_VARIABLE           SetVariable;
  EFI_QUERY_VARIABLE_INFO    QueryVariableInfo;
  // Out: snapshot counts, store use and the largest variable it takes.
  UINT32 Names;
  UINT32 Variables;
  UINT32 Unreadable;
  UINT64 StoreUsed;
  UINT64 StoreSize;
  UINT64 MaxVariableSize;
} VAR_RT_SETUP;

typedef EFI_STATUS (EFIAPI *VAR_RT_ENTRY)(
  IN OUT VAR_RT_SETUP *Setup
  );

#endif

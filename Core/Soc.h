/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026-present Open Handheld Collective
 *   https://github.com/OpenHandheldCollective
 */

/**
  Soc - the Qualcomm SoCs OpenABL knows, by ChipInfo id (GetChipId), and
  everything that differs between them: the name the info card shows, the
  root compatibles of their Linux devicetrees, their carveout table, how
  they get USB host, the runtime services their XBL lacks, and which XBL
  quirks they need. Ids are from Linux's dt-bindings/arm/qcom,ids.h where
  it has them. A chip whose id isn't listed gets none of these.
*/

#ifndef __CORE_SOC_H__
#define __CORE_SOC_H__

#include "Base/OablBase.h"

#include "Base/Text.h"
#include "Core/Carveouts.h"
#include "Core/UsbHostRegs.h"

#define SOC_COMPATIBLES_MAX 2

// XBL bugs a SoC's quirks work around (Efi/Quirks.c).

// SdccDxe's ACMD41 also sets XPC (OCR bit 28, SDXC power control).
#define SOC_QUIRK_SD_XPC (1u << 0)
// PartitionDxe "repairs" a card's GPT, and overwrites an MBR card's MBR.
#define SOC_QUIRK_GPT_CLOBBER (1u << 1)
// The FAT driver gives a volume more FAT-cache groups than its tag array
// holds.
#define SOC_QUIRK_FAT_CACHE (1u << 2)
// The stock ABL passes Android the display id (SM8750).
#define SOC_QUIRK_DISPLAY_ID (1u << 3)
// XBL workarounds OS loaders need: EfiLoaderCode made executable, and
// SetVirtualAddressMap refused where XBL lacks it (Efi/Handover.c).
#define SOC_QUIRK_LOADER (1u << 4)
// The display is set on before the boot, and off at ExitBootServices when
// no devicetree was seen, as LinuxLoader did (Efi/DisplayHandover.c).
#define SOC_QUIRK_PARK_DISPLAY (1u << 5)

// How build.sh builds the ABL for a SoC (Scripts/abl.sh parameters).

// No protected VM firmware (PVMFW_ENABLED=false).
#define SOC_ABL_NO_PVMFW (1u << 0)
// XBL has no kernel protocol (DISABLE_KERNEL_PROTOCOL=1).
#define SOC_ABL_NO_KERNEL_PROTOCOL (1u << 1)
// Bundle edk2's USB host stack, as XBL has none
// (ABL_USB_HOST_BUNDLED_STACK=1).
#define SOC_ABL_BUNDLED_USB (1u << 2)
// TARGET_SOC_SM6115=1.
#define SOC_ABL_TARGET_SM6115 (1u << 3)

// SdccDxe builds that need more than the S18R patch.
typedef enum {
  SOC_SDCC_STOCK,
  SOC_SDCC_SM4450,
  SOC_SDCC_SM6450,
  // Snapdragon G2 Gen 2, which also gets its SD command line pull-up.
  SOC_SDCC_SM7675,
} SOC_SDCC;

typedef struct _SOC_INFO {
  UINT32 Id;
  // Marketing name, or NULL to show ChipInfo's own name.
  CONST CHAR8 *Name;
  // Strings any one of which a devicetree's root compatible lists for this
  // SoC; unused ones are NULL. All NULL if not known.
  CONST CHAR8 *Compatibles[SOC_COMPATIBLES_MAX];
  // No-map carveouts, or NULL to reclaim from the banks alone.
  CONST CARVEOUTS_TABLE *Carveouts;
  // USB host recipe, or USB_HOST_BOARD_NONE for no USB host.
  USB_HOST_BOARD UsbHost;
  // The UEFI_RT_* runtime services XBL lacks, or 0.
  UINT32 RuntimeGaps;
  // SOC_QUIRK_* flags.
  UINT32   Quirks;
  SOC_SDCC Sdcc;
  // The chipset build.sh builds the ABL for this SoC as. SoCs with the same
  // chipset have the same AblSign and Abl.
  CONST CHAR8 *Chipset;
  // The ABL's signing version (qtestsign -v5, -v6 or -v7), or 0 for 7.
  UINT8 AblSign;
  // SOC_ABL_* flags.
  UINT32 Abl;
} SOC_INFO;

// The SoC with ChipInfo id Id, or NULL.
CONST SOC_INFO *
SocById (IN UINT32 Id);

// Whether Soc has any compatibles to match devicetrees by.
BOOLEAN
SocHasCompatibles (IN CONST SOC_INFO *Soc);

// Whether List, a devicetree compatible property (NUL-terminated strings),
// has one of Soc's compatibles.
BOOLEAN
SocMatches (
  IN CONST SOC_INFO *Soc,
  IN OABL_BYTES      List
);

// Returns the carveout table for ChipInfo id Id. NULL means reclaim from
// the banks alone.
CONST CARVEOUTS_TABLE *
SocCarveouts (IN UINT32 Id);

// Picks the USB host recipe for ChipInfo id Id. Fails if there is none.
BOOLEAN
SocUsbHost (
  IN UINT32           Id,
  OUT USB_HOST_BOARD *Out
);

// The UEFI_RT_* runtime services XBL lacks on ChipInfo id Id, or 0.
UINT32
SocRuntimeGaps (IN UINT32 Id);

// Whether ChipInfo id Id needs Quirk, a SOC_QUIRK_* flag.
BOOLEAN
SocHasQuirk (
  IN UINT32 Id,
  IN UINT32 Quirk
);

// The SdccDxe build of ChipInfo id Id.
SOC_SDCC
SocSdcc (IN UINT32 Id);

#endif

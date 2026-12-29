/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026-present Open Handheld Collective
 *   https://github.com/OpenHandheldCollective
 */

/**
  Soc - the Qualcomm SoCs OpenABL knows, and what differs between them.
*/

#include "Core/Soc.h"

#include "Core/EfiData.h"

// The runtime services SetVirtualAddressMap needs.
#define RT_NO_VMAP (UEFI_RT_SET_VIRTUAL_ADDRESS_MAP | UEFI_RT_CONVERT_POINTER)

// Sorted by id. Linux names SoCs by their part number; the SoC string comes
// after the board's in a root compatible list, as in "ayntec,odin2mini",
// "qcom,qcs8550", "qcom,sm8550".
//
// UsbHost: SM8250 and SM6115 have their own recipes. The rest have XBL's
// host stack with the charger behind qcom,pmic_glink (GLINK); the G2 Gen 2
// has the Cliffs XBL, with PmicGlinkDxe and the ADSP, DWC3 at 0xa600000.
// SM7635 (milos) is the same: qcom,pmic-glink, DWC3 at 0xa600000.
//
// RuntimeGaps: SetVirtualAddressMap hangs on SDM845 (a runtime driver fails
// an ASSERT) and SM6115. On SM6115 XBL's runtime code is in the ADSP
// carveout, so none can be called.
STATIC CONST SOC_INFO mSocs[] = {
  {
    .Id          = 321,
    .Name        = "Snapdragon 845",
    .Compatibles = {"qcom,sdm845"},
    .Carveouts   = &gCarveoutsSdm845,
    // EFI runtime shutdown is broken on SDM845. Let the kernel use PSCI for
    // reset and shutdown.
    .RuntimeGaps = RT_NO_VMAP | UEFI_RT_RESET_SYSTEM,
    .Quirks      = SOC_QUIRK_LOADER,
    .Chipset     = "sdm845",
    .AblSign     = 5,
    .Abl         = SOC_ABL_NO_PVMFW | SOC_ABL_NO_KERNEL_PROTOCOL,
  },
  {
    .Id          = 356,
    .Name        = "Snapdragon 865",
    .Compatibles = {"qcom,sm8250"},
    .Carveouts   = &gCarveoutsSm8250,
    .UsbHost     = USB_HOST_BOARD_SM8250,
    .Quirks      =
      SOC_QUIRK_SD_XPC | SOC_QUIRK_GPT_CLOBBER | SOC_QUIRK_FAT_CACHE,
    .Chipset     = "sm8250",
    .AblSign     = 6,
    .Abl         = SOC_ABL_NO_PVMFW,
  },
  {
    .Id          = 444,
    .Name        = "Snapdragon 662",
    .Compatibles = {"qcom,sm6115"},
    .Carveouts   = &gCarveoutsSm6115,
    .UsbHost     = USB_HOST_BOARD_SM6115,
    .RuntimeGaps = UEFI_RT_ALL,
    .Quirks      = SOC_QUIRK_LOADER,
    .Chipset     = "sm6115",
    .AblSign     = 6,
    .Abl         =
      SOC_ABL_NO_PVMFW | SOC_ABL_BUNDLED_USB | SOC_ABL_TARGET_SM6115,
  },
  {
    .Id          = 467,
    .Name        = "Dragonwing QCS6125",
    .Compatibles = {"qcom,sm6125"},
    .Carveouts   = &gCarveoutsSm6125,
    .UsbHost     = USB_HOST_BOARD_SM6115,
    .RuntimeGaps = RT_NO_VMAP,
    .Quirks      = SOC_QUIRK_LOADER,
    .Chipset     = "sm6115",
    .AblSign     = 6,
    .Abl         =
      SOC_ABL_NO_PVMFW | SOC_ABL_BUNDLED_USB | SOC_ABL_TARGET_SM6115,
  },
  {
    .Id          = 531,
    .Name        = "Snapdragon 8+ Gen 1",
    .UsbHost     = USB_HOST_BOARD_GLINK,
    .Chipset     = "sm8475",
    .Abl         = SOC_ABL_NO_PVMFW,
  },
  {
    .Id          = 601,
    .Name        = "Snapdragon G3x Gen 2",
    .Compatibles = {"qcom,sm8550"},
    .Carveouts   = &gCarveoutsSm8550,
    .UsbHost     = USB_HOST_BOARD_GLINK,
    .Quirks      = SOC_QUIRK_SD_XPC,
    .Chipset     = "sm8550",
  },
  {
    .Id          = 603,
    .Name        = "Dragonwing QCS8550",
    .Compatibles = {"qcom,sm8550"},
    .Carveouts   = &gCarveoutsSm8550,
    .UsbHost     = USB_HOST_BOARD_GLINK,
    .Quirks      = SOC_QUIRK_SD_XPC,
    .Chipset     = "sm8550",
  },
  {
    .Id          = 634,
    .Name        = "Snapdragon G2 Gen 1",
    .Compatibles = {"qcom,sm6450"},
    .Carveouts   = &gCarveoutsSm6450,
    .UsbHost     = USB_HOST_BOARD_GLINK,
    .Sdcc        = SOC_SDCC_SM6450,
    .Chipset     = "sm6450",
  },
  {
    .Id          = 636,
    .Name        = "Snapdragon 7s Gen 3",
    // Mainline calls it milos; its first patches used sm7635.
    .Compatibles = {"qcom,milos", "qcom,sm7635"},
    .Carveouts   = &gCarveoutsSm7635,
    .UsbHost     = USB_HOST_BOARD_GLINK,
    .Chipset     = "sm7635",
  },
  {
    .Id          = 639,
    .Name        = "Snapdragon 8 Elite",
    .Compatibles = {"qcom,sm8750"},
    .Carveouts   = &gCarveoutsSm8750,
    .UsbHost     = USB_HOST_BOARD_GLINK,
    .Quirks      =
      SOC_QUIRK_SD_XPC | SOC_QUIRK_DISPLAY_ID | SOC_QUIRK_PARK_DISPLAY,
    .Chipset     = "sm8750",
  },
  {
    .Id          = 654,
    .Name        = "Snapdragon G1 Gen 2",
    .Compatibles = {"qcom,sm4450"},
    .Carveouts   = &gCarveoutsSm4450,
    .UsbHost     = USB_HOST_BOARD_GLINK,
    .Sdcc        = SOC_SDCC_SM4450,
    .Chipset     = "sm4450",
  },
  {
    .Id          = 682,
    .Name        = "Snapdragon G3 Gen 3",
    .Compatibles = {"qcom,sm8650"},
    .Carveouts   = &gCarveoutsSm8650,
    .UsbHost     = USB_HOST_BOARD_GLINK,
    .Quirks      = SOC_QUIRK_SD_XPC | SOC_QUIRK_PARK_DISPLAY,
    .Chipset     = "sm8650",
  },
  {
    .Id          = 700,
    .Name        = "Snapdragon G2 Gen 2",
    .Compatibles = {"qcom,sm7675"},
    .UsbHost     = USB_HOST_BOARD_GLINK,
    .Sdcc        = SOC_SDCC_SM7675,
    .Chipset     = "sm7675",
  },
  {
    .Id          = 706,
    .Name        = "Dragonwing Q8750",
    .Compatibles = {"qcom,sm8750"},
    .Carveouts   = &gCarveoutsSm8750,
    .UsbHost     = USB_HOST_BOARD_GLINK,
    .Quirks      =
      SOC_QUIRK_SD_XPC | SOC_QUIRK_DISPLAY_ID | SOC_QUIRK_PARK_DISPLAY,
    .Chipset     = "sm8750",
  },
  {
    .Id          = 732,
    .Name        = "Dragonwing Q7790",
    .Compatibles = {"qcom,eliza"},
    .Carveouts   = &gCarveoutsQ7790,
    .UsbHost     = USB_HOST_BOARD_GLINK,
    .Quirks      = SOC_QUIRK_PARK_DISPLAY,
    .Chipset     = "q7790",
  },
};

CONST SOC_INFO *
SocById (IN UINT32 Id)
{
  for (UINTN Index = 0; Index < sizeof (mSocs) / sizeof (*mSocs); Index++) {
    if (mSocs[Index].Id == Id) {
      return &mSocs[Index];
    }
  }
  return NULL;
}

BOOLEAN
SocHasCompatibles (IN CONST SOC_INFO *Soc)
{
  return Soc && Soc->Compatibles[0];
}

BOOLEAN
SocMatches (
  IN CONST SOC_INFO *Soc,
  IN OABL_BYTES      List
)
{
  for (UINTN At = 0; At < List.Len;) {
    UINTN End = At;

    while (End < List.Len && List.Ptr[End]) {
      End++;
    }
    if (End == List.Len) {
      return FALSE;
    }
    for (UINTN Index = 0;
         Index < SOC_COMPATIBLES_MAX && Soc->Compatibles[Index]; Index++) {
      if (TextEqStr (
            (OABL_TEXT){(CONST CHAR8 *)List.Ptr + At, End - At},
            Soc->Compatibles[Index]
          )) {
        return TRUE;
      }
    }
    At = End + 1;
  }
  return FALSE;
}

CONST CARVEOUTS_TABLE *
SocCarveouts (IN UINT32 Id)
{
  CONST SOC_INFO *Soc = SocById (Id);

  return Soc ? Soc->Carveouts : NULL;
}

BOOLEAN
SocUsbHost (
  IN UINT32           Id,
  OUT USB_HOST_BOARD *Out
)
{
  CONST SOC_INFO *Soc = SocById (Id);

  if (!Soc || Soc->UsbHost == USB_HOST_BOARD_NONE) {
    return FALSE;
  }
  *Out = Soc->UsbHost;
  return TRUE;
}

UINT32
SocRuntimeGaps (IN UINT32 Id)
{
  CONST SOC_INFO *Soc = SocById (Id);

  return Soc ? Soc->RuntimeGaps : 0;
}

BOOLEAN
SocHasQuirk (
  IN UINT32 Id,
  IN UINT32 Quirk
)
{
  CONST SOC_INFO *Soc = SocById (Id);

  return Soc && (Soc->Quirks & Quirk) != 0;
}

SOC_SDCC
SocSdcc (IN UINT32 Id)
{
  CONST SOC_INFO *Soc = SocById (Id);

  return Soc ? Soc->Sdcc : SOC_SDCC_STOCK;
}

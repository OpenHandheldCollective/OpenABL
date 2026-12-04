/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026-present Open Handheld Collective
 *   https://github.com/OpenHandheldCollective
 */

/**
  Display - draws frames through the Graphics Output Protocol.
*/

#include "Efi/Display.h"

#include "Efi/Handover.h"

// GET_PROTOCOL leaves the console driver bound to the GOP. We only call Blt
// and read the mode.
STATIC EFI_STATUS
OpenGop (
  IN EFI_HANDLE                      Handle,
  OUT EFI_GRAPHICS_OUTPUT_PROTOCOL **Gop
)
{
  VOID      *Interface = NULL;
  EFI_STATUS Status    = gBS->OpenProtocol (
    Handle, &gEfiGraphicsOutputProtocolGuid, &Interface, gImageHandle, NULL,
    EFI_OPEN_PROTOCOL_GET_PROTOCOL
  );

  *Gop = Interface;
  return Status;
}

STATIC DISPLAY
Opened (IN EFI_GRAPHICS_OUTPUT_PROTOCOL *Gop)
{
  return (DISPLAY){Gop, Gop->Mode->Info->HorizontalResolution,
                   Gop->Mode->Info->VerticalResolution};
}

EFI_STATUS
DisplayOpen (OUT DISPLAY *Out)
{
  EFI_GRAPHICS_OUTPUT_PROTOCOL *Gop;
  EFI_HANDLE                   *Handles = NULL;
  EFI_HANDLE                    Handle;
  UINTN                         Count = 0;
  EFI_STATUS                    Status;

  Status = gBS->LocateHandleBuffer (
    ByProtocol, &gEfiGraphicsOutputProtocolGuid, NULL, &Count, &Handles
  );
  if (Status != EFI_SUCCESS) {
    return Status;
  }
  Handle = Count ? Handles[0] : NULL;
  if (Handles) {
    gBS->FreePool (Handles);
  }
  if (!Handle) {
    return EFI_NOT_FOUND;
  }
  Status = OpenGop (Handle, &Gop);
  if (Status != EFI_SUCCESS) {
    return Status;
  }
  *Out = Opened (Gop);
  return EFI_SUCCESS;
}

EFI_STATUS
DisplayOpenPanel (OUT DISPLAY *Out)
{
  EFI_GRAPHICS_OUTPUT_PROTOCOL *Gop;
  EFI_GRAPHICS_OUTPUT_PROTOCOL *First        = NULL;
  EFI_HANDLE                   *Handles      = NULL;
  UINT64                        RegionBase   = 0;
  UINT64                        RegionLength = 0;
  BOOLEAN                       Region;
  UINTN                         Count = 0;
  EFI_STATUS                    Status;

  Status = gBS->LocateHandleBuffer (
    ByProtocol, &gEfiGraphicsOutputProtocolGuid, NULL, &Count, &Handles
  );
  if (Status != EFI_SUCCESS) {
    return Status;
  }
  Region = HandoverDisplayRegion (&RegionBase, &RegionLength);
  for (UINTN Index = 0; Index < Count; Index++) {
    UINT64 Base;

    if (OpenGop (Handles[Index], &Gop) != EFI_SUCCESS) {
      continue;
    }
    Base = Gop->Mode->FrameBufferBase;
    if (Gop->Mode->Info->PixelFormat != PixelBltOnly && Region &&
        RegionBase <= Base && Base < RegionBase + RegionLength) {
      gBS->FreePool (Handles);
      *Out = Opened (Gop);
      return EFI_SUCCESS;
    }
    if (!First) {
      First = Gop;
    }
  }
  if (Handles) {
    gBS->FreePool (Handles);
  }
  if (!First) {
    return EFI_NOT_FOUND;
  }
  *Out = Opened (First);
  return EFI_SUCCESS;
}

#include "Base/Memory.h"
#include "Efi/Qcom.h"

#if defined(__aarch64__)
STATIC BOOLEAN
IsSm8250Display (VOID)
{
  STATIC BOOLEAN Checked = FALSE;
  STATIC BOOLEAN Match   = FALSE;

  if (!Checked) {
    QCOM_CHIP Chip;
    Checked = TRUE;
    if (QcomChip (&Chip)) {
      UINT32    Id   = EFI_ERROR (Chip.Id.Status) ? 0 : Chip.Id.Value;
      OABL_TEXT Name = TextTrim (TextOf (Chip.Name));
      Match          = (Id == 356 || TextStartsWith (Name, "SM8250"));
    }
  }
  return Match;
}

STATIC BOOLEAN
IsSm8550Display (VOID)
{
  STATIC BOOLEAN Checked = FALSE;
  STATIC BOOLEAN Match   = FALSE;

  if (!Checked) {
    QCOM_CHIP Chip;
    Checked = TRUE;
    if (QcomChip (&Chip)) {
      UINT32    Id   = EFI_ERROR (Chip.Id.Status) ? 0 : Chip.Id.Value;
      OABL_TEXT Name = TextTrim (TextOf (Chip.Name));
      Match =
        (Id == 519 || Id == 536 || Id == 600 || Id == 601 || Id == 603 ||
         TextStartsWith (Name, "SM8550") || TextStartsWith (Name, "QCS8550") ||
         TextStartsWith (Name, "QCM8550"));
    }
  }
  return Match;
}

STATIC BOOLEAN mSingleBufferOnly = FALSE;

STATIC UINT32 *mSm8250ShadowFb      = NULL;
STATIC BOOLEAN mSm8250TearInit      = FALSE;
STATIC BOOLEAN mSm8250Frozen        = FALSE;
STATIC UINT32  mSm8250SavedVsyncCfg = 0;
STATIC UINT32  mSm8250SavedAutoref  = 0;
STATIC UINT32  mSm8250SavedTearEn   = 0;
STATIC UINT32  mSm8250SavedLineCnt  = 0;
STATIC UINT32  mSm8250SavedPpVsync  = 0;
STATIC UINT32  mSm8250SavedPpAuto   = 0;
STATIC UINT32  mSm8250SavedPpTear   = 0;
STATIC UINT32  mSm8250SavedCtl0     = 0;
STATIC UINT32  mSm8250SavedCtlFetch = 0;
STATIC UINT32  mSm8250SavedCtlIntf  = 0;
STATIC UINT32 *mSm8550ShadowFb      = NULL;
STATIC BOOLEAN mSm8550ProbeDone     = FALSE;
STATIC BOOLEAN mSm8550PipeOk        = FALSE;
STATIC BOOLEAN mSm8550CanDoubleBuf  = FALSE;
STATIC BOOLEAN mSm8550Frozen        = FALSE;
STATIC BOOLEAN mSm8550OrigDsiCmd    = FALSE;
STATIC UINT32  mSm8550OrigVsyncCfg  = 0;
STATIC UINT32  mSm8550OrigTearEn    = 0;
STATIC UINT32  mSm8550OrigLineCntEn = 0;
STATIC UINT64  mSm8550Base0         = 0;
STATIC UINT64  mSm8550BankStep      = 0;
STATIC UINTN   mSm8550FbSize        = 0;
STATIC UINT64  mSm8550CtlBase       = 0;
STATIC UINT64  mSm8550SsppBase      = 0;
STATIC UINT32  mSm8550FlushBit      = 0;
STATIC UINT64  mSm8550DirtyMask[2]  = {0};

STATIC inline UINT32
DisplayRegRead32 (IN UINT64 Addr)
{
  return *(volatile CONST UINT32 *)(UINTN)Addr;
}

STATIC inline VOID
DisplayRegWrite32 (
  IN UINT64 Addr,
  IN UINT32 Val
)
{
  *(volatile UINT32 *)(UINTN)Addr = Val;
}

STATIC inline UINT32
DisplayNowUs (VOID)
{
  UINT64 Ticks;
  __asm__ volatile ("isb\n\tmrs %0, cntvct_el0" : "=r"(Ticks));
  return (UINT32)(Ticks * 10ULL / 192ULL);
}

STATIC VOID
FlushCacheRange (
  IN UINTN Start,
  IN UINTN End
)
{
  for (UINTN Addr = Start & ~(UINTN)63U; Addr < End; Addr += 64U) {
    __asm__ volatile ("dc cvac, %0" : : "r"(Addr) : "memory");
  }
  __asm__ volatile ("dsb sy" : : : "memory");
}

STATIC VOID
Sm8550WaitIdle (
  IN UINT64 CtlBase,
  IN UINT32 FlushBit
)
{
  UINT32 WaitStartUs = DisplayNowUs ();

  while ((DisplayRegRead32 (CtlBase + 0x018ULL) & FlushBit) != 0U ||
         (DisplayRegRead32 (CtlBase + 0x01CULL) & 0x1U) != 0U) {
    if (DisplayNowUs () - WaitStartUs > 25000U) {
      break;
    }
  }
  if ((DisplayRegRead32 (0x0AE94004ULL) & 0x5U) == 0x5U) {
    WaitStartUs = DisplayNowUs ();
    while ((DisplayRegRead32 (0x0AE94008ULL) & 0x17U) != 0U) {
      if (DisplayNowUs () - WaitStartUs > 25000U) {
        break;
      }
    }
  }
}
#endif

VOID
DisplayFreezeScanout (VOID)
{
#if defined(__aarch64__)
  UINT32 WaitStartUs;
  UINT32 CurSrc;
  UINT32 VsyncCfg;
  UINT32 PpVsyncCfg;
  UINTN  FbSize = 1080U * 1920U * 4U;

  if (!mSm8550Frozen && IsSm8550Display () && mSm8550PipeOk) {
    Sm8550WaitIdle (mSm8550CtlBase, mSm8550FlushBit);
    CurSrc = DisplayRegRead32 (mSm8550SsppBase + 0x014ULL);
    if (mSm8550ShadowFb) {
      gBS->CopyMem (
        (VOID *)(UINTN)mSm8550Base0, mSm8550ShadowFb, mSm8550FbSize
      );
      FlushCacheRange (
        (UINTN)mSm8550Base0, (UINTN)mSm8550Base0 + mSm8550FbSize
      );
    } else if (CurSrc != (UINT32)mSm8550Base0) {
      gBS->CopyMem (
        (VOID *)(UINTN)mSm8550Base0, (VOID *)(UINTN)CurSrc, mSm8550FbSize
      );
      FlushCacheRange (
        (UINTN)mSm8550Base0, (UINTN)mSm8550Base0 + mSm8550FbSize
      );
    }
    if (CurSrc != (UINT32)mSm8550Base0) {
      DisplayRegWrite32 (mSm8550SsppBase + 0x014ULL, (UINT32)mSm8550Base0);
      __asm__ volatile ("dsb sy" : : : "memory");
      DisplayRegWrite32 (mSm8550CtlBase + 0x018ULL, mSm8550FlushBit);
      __asm__ volatile ("dsb sy" : : : "memory");
      if ((DisplayRegRead32 (0x0AE94004ULL) & 0x5U) == 0x5U &&
          (DisplayRegRead32 (0x0AE362B4ULL) & 0x80000000U) == 0U) {
        DisplayRegWrite32 (mSm8550CtlBase + 0x01CULL, 1U);
        __asm__ volatile ("dsb sy" : : : "memory");
      }
      Sm8550WaitIdle (mSm8550CtlBase, mSm8550FlushBit);
    }
    if (mSm8550OrigDsiCmd) {
      DisplayRegWrite32 (0x0AE36288ULL, mSm8550OrigVsyncCfg);
      DisplayRegWrite32 (0x0AE36284ULL, mSm8550OrigTearEn);
      DisplayRegWrite32 (0x0AE360A8ULL, mSm8550OrigLineCntEn);
      __asm__ volatile ("dsb sy" : : : "memory");
    }
    gBS->Stall (2000);
    mSm8550Frozen = TRUE;
    return;
  }

  if (mSm8250Frozen || !IsSm8250Display ()) {
    return;
  }
  // Match SM8250 Command-Mode DSI0 (DSI_0_CTRL ENABLE | CMD_MODE_EN = 0x5)
  // scanning out from XBL's 0x9C000000 Display Reserved aperture.
  if ((*(volatile CONST UINT32 *)(UINTN)0x0AE94004ULL & 0x5U) != 0x5U ||
      (*(volatile CONST UINT32 *)(UINTN)0x0AE05014ULL & 0xFE000000U) !=
        0x9C000000U) {
    return;
  }

  // Wait for any pending page-flip flush to be consumed.
  WaitStartUs = DisplayNowUs ();
  while ((*(volatile CONST UINT32 *)(UINTN)0x0AE02018ULL & 0x1U) != 0U) {
    if (DisplayNowUs () - WaitStartUs > 30000U) {
      break;
    }
  }

  // Ensure SSPP_VIG0_SRC0_ADDR points at the primary 0x9C000000 base inside
  // XBL's 8 MiB Display Reserved carveout before Reclaim() promotes any DRAM.
  CurSrc = *(volatile CONST UINT32 *)(UINTN)0x0AE05014ULL;
  if (CurSrc != 0x9C000000U) {
    if (mSm8250ShadowFb) {
      gBS->CopyMem ((VOID *)(UINTN)0x9C000000ULL, mSm8250ShadowFb, FbSize);
    } else {
      gBS->CopyMem (
        (VOID *)(UINTN)0x9C000000ULL, (VOID *)(UINTN)CurSrc, FbSize
      );
    }
    FlushCacheRange (0x9C000000U, 0x9C000000U + FbSize);
    *(volatile UINT32 *)(UINTN)0x0AE05014ULL = 0x9C000000U;
    __asm__ volatile ("dsb sy" : : : "memory");
    *(volatile UINT32 *)(UINTN)0x0AE02018ULL = 0x00000001U;
    __asm__ volatile ("dsb sy" : : : "memory");
    WaitStartUs = DisplayNowUs ();
    while ((*(volatile CONST UINT32 *)(UINTN)0x0AE02018ULL & 0x1U) != 0U) {
      if (DisplayNowUs () - WaitStartUs > 30000U) {
        break;
      }
    }
  }

  // Give the panel one full 60 Hz refresh (25 ms) so the final splash frame is
  // completely latched into the Command-Mode AMOLED's internal SRAM GRAM.
  gBS->Stall (25000);

  // Save registers before detaching TE/Autorefresh/SSPP so
  // DisplayUnfreezeScanout can restore scanout if an OS image or reset action
  // returns to the menu.
  VsyncCfg             = DisplayRegRead32 (0x0AE6BA88ULL);
  PpVsyncCfg           = DisplayRegRead32 (0x0AE71004ULL);
  mSm8250SavedVsyncCfg = VsyncCfg;
  mSm8250SavedAutoref  = DisplayRegRead32 (0x0AE6BAB4ULL);
  mSm8250SavedTearEn   = DisplayRegRead32 (0x0AE6BA84ULL);
  mSm8250SavedLineCnt  = DisplayRegRead32 (0x0AE6B0A8ULL);
  mSm8250SavedPpVsync  = PpVsyncCfg;
  mSm8250SavedPpAuto   = DisplayRegRead32 (0x0AE71030ULL);
  mSm8250SavedPpTear   = DisplayRegRead32 (0x0AE71000ULL);
  mSm8250SavedCtl0     = DisplayRegRead32 (0x0AE02000ULL);
  mSm8250SavedCtlFetch = DisplayRegRead32 (0x0AE020FCULL);
  mSm8250SavedCtlIntf  = DisplayRegRead32 (0x0AE0212CULL);

  // Disconnect external TE and disable hardware Autorefresh on INTF_1 and PP_0
  // so no new Command-Mode frame kickoffs start after this point.
  DisplayRegWrite32 (0x0AE6BA88ULL, VsyncCfg & ~0x00100000U);
  DisplayRegWrite32 (0x0AE6BAB4ULL, 0U);
  DisplayRegWrite32 (0x0AE71004ULL, PpVsyncCfg & ~0x00100000U);
  DisplayRegWrite32 (0x0AE71030ULL, 0U);
  __asm__ volatile ("dsb sy" : : : "memory");

  // Wait one full frame (25 ms) for any already-started DSC frame transfer to
  // finish cleanly into panel SRAM GRAM before disabling TearCheck and SSPP.
  gBS->Stall (25000);

  DisplayRegWrite32 (0x0AE6BA84ULL, 0U);
  DisplayRegWrite32 (0x0AE6B0A8ULL, 0U);
  DisplayRegWrite32 (0x0AE71000ULL, 0U);

  // Detach SSPP_VIG0 fetch/blend on CTL_0 without asserting CTL_START: the
  // Command-Mode panel holds the splash from its own SRAM GRAM while DPU
  // performs zero AXI/SMMU memory reads across ExitBootServices() and Linux's
  // arm-smmu reset.
  DisplayRegWrite32 (0x0AE02000ULL, 0x01000000U);
  DisplayRegWrite32 (0x0AE020FCULL, 0U);
  DisplayRegWrite32 (0x0AE0212CULL, 0U);
  DisplayRegWrite32 (0x0AE02018ULL, 0x00020041U);
  __asm__ volatile ("dsb sy" : : : "memory");

  mSm8250Frozen = TRUE;
#endif
}

VOID
DisplayUnfreezeScanout (IN BOOLEAN BankReleased)
{
#if defined(__aarch64__)
  if (BankReleased) {
    mSingleBufferOnly   = TRUE;
    mSm8550CanDoubleBuf = FALSE;
  }
  if (mSm8550Frozen) {
    mSm8550Frozen    = FALSE;
    mSm8550ProbeDone = FALSE;
    mSm8550PipeOk    = FALSE;
  }
  if (!mSm8250Frozen) {
    return;
  }
  DisplayRegWrite32 (0x0AE02000ULL, mSm8250SavedCtl0);
  DisplayRegWrite32 (0x0AE020FCULL, mSm8250SavedCtlFetch);
  DisplayRegWrite32 (0x0AE0212CULL, mSm8250SavedCtlIntf);
  DisplayRegWrite32 (0x0AE6BA88ULL, mSm8250SavedVsyncCfg);
  DisplayRegWrite32 (0x0AE6BA84ULL, mSm8250SavedTearEn);
  DisplayRegWrite32 (0x0AE6B0A8ULL, mSm8250SavedLineCnt);
  DisplayRegWrite32 (0x0AE6BAB4ULL, mSm8250SavedAutoref);
  DisplayRegWrite32 (0x0AE71004ULL, mSm8250SavedPpVsync);
  DisplayRegWrite32 (0x0AE71000ULL, mSm8250SavedPpTear);
  DisplayRegWrite32 (0x0AE71030ULL, mSm8250SavedPpAuto);
  DisplayRegWrite32 (0x0AE02018ULL, 0x00020041U);
  __asm__ volatile ("dsb sy" : : : "memory");
  mSm8250Frozen   = FALSE;
  mSm8250TearInit = FALSE;
#else
  (VOID)BankReleased;
#endif
}

VOID
DisplayBlit (
  IN DISPLAY      *Display,
  IN CONST UINT32 *Pixels,
  IN UINT32        Stride,
  IN UINT32        X,
  IN UINT32        Y,
  IN UINT32        W,
  IN UINT32        H
)
{
  EFI_GRAPHICS_OUTPUT_MODE_INFORMATION *Info = Display->Gop->Mode->Info;

  if ((UINT64)X + W > Info->HorizontalResolution ||
      (UINT64)Y + H > Info->VerticalResolution || W == 0 || H == 0) {
    return;
  }
#if defined(__aarch64__)
  if (!mSm8250Frozen && IsSm8250Display () &&
      Info->HorizontalResolution == 1080 && Info->VerticalResolution == 1920 &&
      (*(volatile CONST UINT32 *)(UINTN)0x0AE94004ULL & 0x1U) != 0U &&
      (*(volatile CONST UINT32 *)(UINTN)0x0AE05014ULL & 0xFE000000U) ==
        0x9C000000U) {
    STATIC BOOLEAN mRingInit     = FALSE;
    STATIC BOOLEAN mCanDoubleBuf = FALSE;
    STATIC UINT64  mDirtyMask[2] = {0};
    CONST UINT64   AllStripsMask = (1ULL << 60) - 1ULL;
    UINT32         WaitStartUs;
    UINTN          Pitch  = (UINTN)Info->PixelsPerScanLine * 4U;
    UINTN          FbSize = (UINTN)Info->VerticalResolution * Pitch;
    UINTN          ScanoutIdx;
    UINTN          NextIdx;
    UINT32         FirstStrip;
    UINT32         LastStrip;
    UINT64         BlitMask;
    UINT64         CopyMask;
    UINT64         CleanMask;
    UINT64         DstBase;

    if (!mSm8250ShadowFb) {
      mSm8250ShadowFb = AllocatePool (FbSize);
      if (mSm8250ShadowFb) {
        ZeroMem (mSm8250ShadowFb, FbSize);
      }
    }

    if (!mRingInit) {
      UINT64 RegionBase = 0;
      UINT64 RegionLen  = 0;

      mRingInit = TRUE;
      if (HandoverDisplayRegion (&RegionBase, &RegionLen) &&
          RegionBase <= 0x9C000000ULL &&
          RegionBase + RegionLen >= 0x9D000000ULL) {
        mCanDoubleBuf = TRUE;
      }
      mDirtyMask[0] = AllStripsMask;
      mDirtyMask[1] = AllStripsMask;
    }

    // One-time hardware TearCheck fix for the <DSITEUsingDedicatedTEPin>True
    // tag omitted in Retroid's Panel_vtdr6130_visionox_cog_1080p_cmd.xml:
    //   0x0AE6BA88 (SYNC_CONFIG_VSYNC) |= BIT(20) (hw_vsync_mode = 1)
    // With DisplayDxe's VSYNC_INIT_VAL = 0 and START_POS = 21 (0x15), each
    // physical 60 Hz TE rising edge on GPIO 66 resets rd_ptr_line_count to 0
    // (instead of counting to 0xFFFF = 566 ms) and kicks off the DSI frame
    // transfer 21 lines (0.18 ms) into the panel's 8.50 ms VBLANK.
    if (!mSm8250TearInit) {
      UINT32 VsyncCfg = *(volatile CONST UINT32 *)(UINTN)0x0AE6BA88ULL;
      mSm8250TearInit = TRUE;
      *(volatile UINT32 *)(UINTN)0x0AE6BA88ULL = VsyncCfg | 0x00100000U;
      *(volatile UINT32 *)(UINTN)0x0AE6BA84ULL = 1U;
      *(volatile UINT32 *)(UINTN)0x0AE6B0A8ULL = 1U;
      __asm__ volatile ("dsb sy" : : : "memory");
    }

    // Wait if a previous page flip is still pending in CTL_0_FLUSH
    WaitStartUs = DisplayNowUs ();
    while ((*(volatile CONST UINT32 *)(UINTN)0x0AE02018ULL & 0x1U) != 0U) {
      if (DisplayNowUs () - WaitStartUs > 25000U) {
        break;
      }
    }

    BOOLEAN UseDoubleBuf = mCanDoubleBuf && !mSingleBufferOnly;
    ScanoutIdx =
      (UseDoubleBuf &&
       (*(volatile CONST UINT32 *)(UINTN)0x0AE05014ULL) >= 0x9C800000U)
        ? 1U
        : 0U;
    NextIdx    = UseDoubleBuf ? (ScanoutIdx ^ 1U) : 0U;
    FirstStrip = Y / 32U;
    LastStrip  = (Y + H - 1U) / 32U;
    BlitMask   = ((2ULL << LastStrip) - 1ULL) & ~((1ULL << FirstStrip) - 1ULL);
    CopyMask   = UseDoubleBuf ? mDirtyMask[NextIdx] : 0ULL;
    if (X == 0 && Y == 0 && W == Info->HorizontalResolution &&
        H == Info->VerticalResolution) {
      CopyMask = 0ULL;
    }
    CleanMask = CopyMask | BlitMask;
    DstBase   = 0x9C000000ULL + (UINT64)NextIdx * 0x00800000ULL;

    if (mSm8250ShadowFb) {
      UINT8 *ShadowBytes = (UINT8 *)mSm8250ShadowFb;
      if (X == 0 && W == Info->HorizontalResolution &&
          Stride == Info->PixelsPerScanLine) {
        gBS->CopyMem (
          ShadowBytes + (UINTN)Y * Pitch, (VOID *)Pixels, (UINTN)H * Pitch
        );
      } else {
        for (UINT32 Row = 0; Row < H; Row++) {
          gBS->CopyMem (
            ShadowBytes + (UINTN)(Y + Row) * Pitch + (UINTN)X * 4U,
            (VOID *)(Pixels + (UINTN)Row * Stride), (UINTN)W * 4U
          );
        }
      }

      for (UINT32 Strip = 0; Strip < 60U; Strip++) {
        if ((CleanMask & (1ULL << Strip)) != 0) {
          UINTN  Offset   = (UINTN)Strip * 32U * Pitch;
          UINT32 StripEnd = Strip + 1U;
          while (StripEnd < 60U && (CleanMask & (1ULL << StripEnd)) != 0) {
            StripEnd++;
          }
          gBS->CopyMem (
            (VOID *)(UINTN)(DstBase + Offset), ShadowBytes + Offset,
            (UINTN)(StripEnd - Strip) * 32U * Pitch
          );
          Strip = StripEnd - 1U;
        }
      }
    }

    for (UINT32 Strip = 0; Strip < 60U; Strip++) {
      if ((CleanMask & (1ULL << Strip)) != 0) {
        UINTN  Start    = (UINTN)DstBase + (UINTN)Strip * 32U * Pitch;
        UINT32 StripEnd = Strip + 1U;
        while (StripEnd < 60U && (CleanMask & (1ULL << StripEnd)) != 0) {
          StripEnd++;
        }
        UINTN End = (UINTN)DstBase + (UINTN)StripEnd * 32U * Pitch;
        FlushCacheRange (Start, End);
        Strip = StripEnd - 1U;
      }
    }

    if (UseDoubleBuf) {
      mDirtyMask[ScanoutIdx] |= BlitMask;
      mDirtyMask[NextIdx] = 0ULL;
    } else {
      mDirtyMask[0] = 0ULL;
    }

    // Commit SSPP_VIG0_SRC0_ADDR and arm CTL_0_FLUSH (BIT(0) VIG0) for the
    // next TE-gated hardware autorefresh kickoff.
    *(volatile UINT32 *)(UINTN)0x0AE05014ULL = (UINT32)DstBase;
    __asm__ volatile ("dsb sy" : : : "memory");
    *(volatile UINT32 *)(UINTN)0x0AE02018ULL = 0x00000001U;
    __asm__ volatile ("dsb sy" : : : "memory");

    // Wait up to 25 ms for CTL_0_FLUSH to be consumed by the TE-gated kickoff.
    WaitStartUs = DisplayNowUs ();
    while ((*(volatile CONST UINT32 *)(UINTN)0x0AE02018ULL & 0x1U) != 0U) {
      if (DisplayNowUs () - WaitStartUs > 25000U) {
        break;
      }
    }
    return;
  }

  // SM8550 (DPU 9.0, MDP_BASE 0x0AE01000): hardware TE-synced double-buffered
  // page-flipping across XBL's splash_region (0xB8000000, 43 MiB on RP6/Odin2)
  // so scrolling never tears across active DSI scanout or stalls in Gop->Blt.
  if (!mSm8550Frozen && IsSm8550Display () &&
      Display->Gop->Mode->FrameBufferBase != 0 &&
      Info->PixelFormat != PixelBltOnly && Info->VerticalResolution <= 2048U &&
      (DisplayRegRead32 (0x0AE94004ULL) & 0x1U) != 0U) {
    UINTN  Pitch     = (UINTN)Info->PixelsPerScanLine * 4U;
    UINTN  FbSize    = (UINTN)Info->VerticalResolution * Pitch;
    UINT32 NumStrips = (Info->VerticalResolution + 31U) / 32U;
    UINT64 AllStrips =
      (NumStrips >= 64U) ? ~0ULL : ((1ULL << NumStrips) - 1ULL);

    if (!mSm8550ProbeDone) {
      STATIC CONST UINT32 VigFlush[4] = {1U << 0, 1U << 1, 1U << 2, 1U << 18};
      STATIC CONST UINT32 DmaFlush[6] = {1U << 11, 1U << 12, 1U << 24,
                                         1U << 25, 1U << 13, 1U << 14};
      UINT64              RegionBase  = 0;
      UINT64              RegionLen   = 0;
      UINT64              Base0       = Display->Gop->Mode->FrameBufferBase;
      UINT64 BankStep = ((UINT64)FbSize + 0xFFFFFULL) & ~(UINT64)0xFFFFFULL;

      mSm8550ProbeDone = TRUE;
      if ((Base0 & 0xFFFFFFFF00000000ULL) == 0ULL &&
          HandoverDisplayRegion (&RegionBase, &RegionLen) &&
          RegionBase <= Base0 && RegionBase + RegionLen >= Base0 + FbSize) {
        UINT64 FoundSspp  = 0;
        UINT32 FoundFlush = 0;
        UINT64 FoundCtl   = 0;

        for (UINTN Idx = 0; Idx < 4U && !FoundSspp; Idx++) {
          UINT64 Sspp = 0x0AE05000ULL + (UINT64)Idx * 0x2000ULL;
          if (DisplayRegRead32 (Sspp + 0x014ULL) == (UINT32)Base0 &&
              (DisplayRegRead32 (Sspp + 0x038ULL) & 0x1U) == 0U) {
            FoundSspp  = Sspp;
            FoundFlush = VigFlush[Idx];
          }
        }
        for (UINTN Idx = 0; Idx < 6U && !FoundSspp; Idx++) {
          UINT64 Sspp = 0x0AE25000ULL + (UINT64)Idx * 0x2000ULL;
          if (DisplayRegRead32 (Sspp + 0x014ULL) == (UINT32)Base0 &&
              (DisplayRegRead32 (Sspp + 0x038ULL) & 0x1U) == 0U) {
            FoundSspp  = Sspp;
            FoundFlush = DmaFlush[Idx];
          }
        }

        for (UINTN Idx = 0; Idx < 6U; Idx++) {
          UINT64 Ctl = 0x0AE16000ULL + (UINT64)Idx * 0x1000ULL;
          if ((DisplayRegRead32 (Ctl + 0x0F4ULL) & 0x2U) != 0U) {
            FoundCtl = Ctl;
            break;
          }
        }
        if (!FoundCtl) {
          for (UINTN Idx = 0; Idx < 6U; Idx++) {
            UINT64 Ctl = 0x0AE16000ULL + (UINT64)Idx * 0x1000ULL;
            if (DisplayRegRead32 (Ctl + 0x0FCULL) != 0U) {
              FoundCtl = Ctl;
              break;
            }
          }
        }

        if (FoundSspp && FoundCtl) {
          if (!mSm8550ShadowFb) {
            mSm8550ShadowFb = AllocatePool (FbSize);
          }
          if (mSm8550ShadowFb) {
            gBS->CopyMem (mSm8550ShadowFb, (VOID *)(UINTN)Base0, FbSize);
            mSm8550Base0    = Base0;
            mSm8550BankStep = BankStep;
            mSm8550FbSize   = FbSize;
            mSm8550CtlBase  = FoundCtl;
            mSm8550SsppBase = FoundSspp;
            mSm8550FlushBit = FoundFlush;
            mSm8550CanDoubleBuf =
              !mSingleBufferOnly &&
              (RegionBase + RegionLen >= Base0 + BankStep + FbSize);
            mSm8550DirtyMask[0] = AllStrips;
            mSm8550DirtyMask[1] = AllStrips;
            mSm8550PipeOk       = TRUE;

            // Connect physical external TE on INTF_1 (0x0AE36000) for
            // Command-Mode DSI0 panels (Retroid VTDR6130 / AYN), saving XBL's
            // original INTF_1 TearCheck state for DisplayFreezeScanout().
            mSm8550OrigDsiCmd =
              ((DisplayRegRead32 (0x0AE94004ULL) & 0x5U) == 0x5U);
            if (mSm8550OrigDsiCmd) {
              mSm8550OrigVsyncCfg  = DisplayRegRead32 (0x0AE36288ULL);
              mSm8550OrigTearEn    = DisplayRegRead32 (0x0AE36284ULL);
              mSm8550OrigLineCntEn = DisplayRegRead32 (0x0AE360A8ULL);
              DisplayRegWrite32 (
                0x0AE36288ULL, mSm8550OrigVsyncCfg | 0x00100000U
              );
              DisplayRegWrite32 (0x0AE36284ULL, 1U);
              DisplayRegWrite32 (0x0AE360A8ULL, 1U);
              __asm__ volatile ("dsb sy" : : : "memory");
            }
          }
        }
      }
    }

    if (mSm8550PipeOk && mSm8550ShadowFb && FbSize == mSm8550FbSize) {
      UINTN  ScanoutIdx;
      UINTN  NextIdx;
      UINT32 FirstStrip = Y / 32U;
      UINT32 LastStrip  = (Y + H - 1U) / 32U;
      UINT64 BlitMask =
        ((LastStrip >= 63U) ? ~0ULL : ((2ULL << LastStrip) - 1ULL)) &
        ~((1ULL << FirstStrip) - 1ULL);
      UINT64 CopyMask;
      UINT64 CleanMask;
      UINT64 DstBase;
      UINT8 *ShadowBytes = (UINT8 *)mSm8550ShadowFb;

      Sm8550WaitIdle (mSm8550CtlBase, mSm8550FlushBit);

      ScanoutIdx =
        (mSm8550CanDoubleBuf && DisplayRegRead32 (mSm8550SsppBase + 0x014ULL) >=
                                  (UINT32)(mSm8550Base0 + mSm8550BankStep))
          ? 1U
          : 0U;
      NextIdx  = mSm8550CanDoubleBuf ? (ScanoutIdx ^ 1U) : 0U;
      CopyMask = mSm8550CanDoubleBuf ? mSm8550DirtyMask[NextIdx] : 0ULL;
      if (X == 0 && Y == 0 && W == Info->HorizontalResolution &&
          H == Info->VerticalResolution) {
        CopyMask = 0ULL;
      }
      CleanMask = CopyMask | BlitMask;
      DstBase   = mSm8550Base0 + (UINT64)NextIdx * mSm8550BankStep;

      if (X == 0 && W == Info->HorizontalResolution &&
          Stride == Info->PixelsPerScanLine) {
        gBS->CopyMem (
          ShadowBytes + (UINTN)Y * Pitch, (VOID *)Pixels, (UINTN)H * Pitch
        );
      } else {
        for (UINT32 Row = 0; Row < H; Row++) {
          gBS->CopyMem (
            ShadowBytes + (UINTN)(Y + Row) * Pitch + (UINTN)X * 4U,
            (VOID *)(Pixels + (UINTN)Row * Stride), (UINTN)W * 4U
          );
        }
      }

      for (UINT32 Strip = 0; Strip < NumStrips; Strip++) {
        if ((CleanMask & (1ULL << Strip)) != 0ULL) {
          UINTN  Offset   = (UINTN)Strip * 32U * Pitch;
          UINT32 StripEnd = Strip + 1U;
          UINTN  EndRow;
          UINTN  CopyLen;

          while (StripEnd < NumStrips &&
                 (CleanMask & (1ULL << StripEnd)) != 0ULL) {
            StripEnd++;
          }
          EndRow = (UINTN)StripEnd * 32U;
          if (EndRow > Info->VerticalResolution) {
            EndRow = Info->VerticalResolution;
          }
          CopyLen = (EndRow - (UINTN)Strip * 32U) * Pitch;
          gBS->CopyMem (
            (VOID *)(UINTN)(DstBase + Offset), ShadowBytes + Offset, CopyLen
          );
          FlushCacheRange (
            (UINTN)(DstBase + Offset), (UINTN)(DstBase + Offset + CopyLen)
          );
          Strip = StripEnd - 1U;
        }
      }

      if (mSm8550CanDoubleBuf) {
        mSm8550DirtyMask[ScanoutIdx] |= BlitMask;
        mSm8550DirtyMask[NextIdx] = 0ULL;
      } else {
        mSm8550DirtyMask[0] = 0ULL;
      }

      DisplayRegWrite32 (mSm8550SsppBase + 0x014ULL, (UINT32)DstBase);
      __asm__ volatile ("dsb sy" : : : "memory");
      DisplayRegWrite32 (mSm8550CtlBase + 0x018ULL, mSm8550FlushBit);
      __asm__ volatile ("dsb sy" : : : "memory");
      if ((DisplayRegRead32 (0x0AE94004ULL) & 0x5U) == 0x5U &&
          (DisplayRegRead32 (0x0AE362B4ULL) & 0x80000000U) == 0U) {
        DisplayRegWrite32 (mSm8550CtlBase + 0x01CULL, 1U);
        __asm__ volatile ("dsb sy" : : : "memory");
      }

      if (!mSm8550CanDoubleBuf) {
        Sm8550WaitIdle (mSm8550CtlBase, mSm8550FlushBit);
      }
      return;
    }
  }
#endif
  // A BltPixel is {blue, green, red, reserved}, which is a little-endian
  // 0x00RRGGBB.
  Display->Gop->Blt (
    Display->Gop, (EFI_GRAPHICS_OUTPUT_BLT_PIXEL *)Pixels, EfiBltBufferToVideo,
    0, 0, X, Y, W, H, (UINTN)Stride * sizeof (EFI_GRAPHICS_OUTPUT_BLT_PIXEL)
  );
}

/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026-present Open Handheld Collective
 *   https://github.com/OpenHandheldCollective
 */

/**
  Input - maps firmware key events and DT-configured handheld UART D-Pad
  events to UI inputs.
*/

#include "Efi/Input.h"

#include "Base/Memory.h"
#include "Base/Text.h"
#include "Efi/Efi.h"
#include "Efi/Qcom.h"

// EFI_TLMM_PROTOCOL_GUID (DALTLMM.dll): used to configure TLMM UART pins
// and MCU enable/reset GPIOs for DT-configured handheld UART gamepads.
STATIC EFI_GUID mTlmmGuid = {0xad9aec18,
                             0x7bf0,
                             0x4809,
                             {0x9e, 0x96, 0x30, 0x12, 0x30, 0x9f, 0x3d, 0xf7}};

typedef struct _TLMM_PROTOCOL {
  UINT64 Revision;
  EFI_STATUS (EFIAPI *ConfigGpio) (
    IN UINT32 Config,
    IN UINT32 Enable
  );
  VOID *ConfigGpioGroup;
  EFI_STATUS (EFIAPI *GpioIn) (
    IN UINT32   Config,
    OUT UINT32 *Value
  );
  EFI_STATUS (EFIAPI *GpioOut) (
    IN UINT32 Config,
    IN UINT32 Value
  );
} TLMM_PROTOCOL;

// EFI_CLOCK_PROTOCOL_GUID (ClockDxe.dll): used to enable the QUPv3 wrapper
// and serial engine clocks before accessing QUPv3 MMIO registers.
STATIC EFI_GUID mClockGuid = {0x241afae6,
                              0x885f,
                              0x4f6c,
                              {0xa7, 0xea, 0xc2, 0x8e, 0xab, 0x79, 0xc3, 0xe5}};

#define CLOCK_FREQUENCY_HZ_CLOSEST 2U

typedef struct _CLOCK_PROTOCOL CLOCK_PROTOCOL;
struct _CLOCK_PROTOCOL {
  UINT64 Version;
  EFI_STATUS (EFIAPI *GetClockID) (
    IN CLOCK_PROTOCOL *This,
    IN CONST CHAR8    *ClockName,
    OUT UINTN         *ClockId
  );
  EFI_STATUS (EFIAPI *EnableClock) (
    IN CLOCK_PROTOCOL *This,
    IN UINTN           ClockId
  );
  EFI_STATUS (EFIAPI *DisableClock) (
    IN CLOCK_PROTOCOL *This,
    IN UINTN           ClockId
  );
  EFI_STATUS (EFIAPI *IsClockEnabled) (
    IN CLOCK_PROTOCOL *This,
    IN UINTN           ClockId,
    OUT BOOLEAN       *IsEnabled
  );
  EFI_STATUS (EFIAPI *IsClockOn) (
    IN CLOCK_PROTOCOL *This,
    IN UINTN           ClockId,
    OUT BOOLEAN       *IsOn
  );
  EFI_STATUS (EFIAPI *SetClockFreqHz) (
    IN CLOCK_PROTOCOL *This,
    IN UINTN           ClockId,
    IN UINT32          FreqHz,
    IN UINT32          Match,
    OUT UINT32        *ResultFreqHz
  );
};

#define TLMM_GPIO_ENABLE  1U
#define TLMM_GPIO_INPUT   0U
#define TLMM_GPIO_OUTPUT  1U
#define TLMM_GPIO_NO_PULL 0U
#define TLMM_GPIO_PULL_UP 3U
#define TLMM_GPIO_2MA     0U
#define TLMM_GPIO_16MA    7U
#define TLMM_GPIO_LOW     0U
#define TLMM_GPIO_HIGH    1U

STATIC UINT32
TlmmCfg (
  IN UINT16 Gpio,
  IN UINT8  Func,
  IN UINT8  Dir,
  IN UINT8  Pull,
  IN UINT8  Drv
)
{
  return ((UINT32)(Func & 0xFU)) | (((UINT32)(Gpio & 0x3FFU)) << 4) |
         (((UINT32)(Dir & 0x1U)) << 14) | (((UINT32)(Pull & 0x3U)) << 15) |
         (((UINT32)(Drv & 0x7U)) << 17);
}

STATIC BOOLEAN         mPadProtocolsInit;
STATIC TLMM_PROTOCOL  *mTlmm;
STATIC CLOCK_PROTOCOL *mClock;

STATIC VOID *
OpenFirst (IN EFI_GUID *Guid)
{
  EFI_HANDLE *Handles   = NULL;
  UINTN       Count     = LocateHandles (Guid, &Handles);
  VOID       *Interface = Count ? GetProtocol (Handles[0], Guid) : NULL;

  if (Handles) {
    gBS->FreePool (Handles);
  }
  return Interface;
}

STATIC VOID
EnsurePadProtocols (VOID)
{
  if (mPadProtocolsInit) {
    return;
  }
  mPadProtocolsInit = TRUE;
  mTlmm             = OpenFirst (&mTlmmGuid);
  mClock            = OpenFirst (&mClockGuid);
}

// Moorechip QUPv3 GENI UART handheld gamepad (configured from devicetree)

typedef struct _PAD_CLOCK {
  CONST CHAR8 *SeClockName;
  UINT64       VoteReg;
  UINT32       VoteBits;
  UINT64       RcgBase;
  UINT8        UartFunc;
} PAD_CLOCK;

STATIC inline UINT32
RegRead32 (IN UINT64 Addr)
{
  return *(volatile CONST UINT32 *)(UINTN)Addr;
}

STATIC inline VOID
RegWrite32 (
  IN UINT64 Addr,
  IN UINT32 Val
)
{
  *(volatile UINT32 *)(UINTN)Addr = Val;
}

STATIC VOID
PadGpioOut (
  IN UINT16 Gpio,
  IN UINT32 Value
)
{
  UINT32 Cfg;

  if (!mTlmm || Gpio == DT_NO_GPIO) {
    return;
  }
  Cfg = TlmmCfg (Gpio, 0, TLMM_GPIO_OUTPUT, TLMM_GPIO_NO_PULL, TLMM_GPIO_2MA);
  (VOID)mTlmm->ConfigGpio (Cfg, TLMM_GPIO_ENABLE);
  (VOID)mTlmm->GpioOut (Cfg, Value);
}

// Validates that the devicetree's UART base and TX/RX pins match a known QUPv3
// serial engine on the running SoC before touching any GCC clock or TLMM
// register.
STATIC BOOLEAN
GamepadClockOf (
  IN CONST DT_GAMEPAD *Pad,
  OUT PAD_CLOCK       *Out
)
{
  QCOM_CHIP Chip;
  UINT32    Id;
  OABL_TEXT Name;

  if (!QcomChip (&Chip)) {
    return FALSE;
  }
  Id   = EFI_ERROR (Chip.Id.Status) ? 0 : Chip.Id.Value;
  Name = TextTrim (TextOf (Chip.Name));

  // SM8250 QUPv3_2 SE2 (uart16 @ 0x00888000, gpio50/51 func 1).
  if ((Id == 356 || TextStartsWith (Name, "SM8250")) &&
      Pad->UartBase == 0x00888000ULL && Pad->TxGpio == 50 &&
      Pad->RxGpio == 51) {
    *Out = (PAD_CLOCK){
      .SeClockName = "gcc_qupv3_wrap2_s2_clk",
      .VoteReg     = 0x00152010ULL,
      .VoteBits    = (1U << 6) | (1U << 0) | (1U << 1) | (1U << 2) | (1U << 3),
      .RcgBase     = 0x0011E270ULL,
      .UartFunc    = 1,
    };
    return TRUE;
  }

  // SM8550 / QCS8550 / QCM8550 QUPv3_2 SE7 (uart15 @ 0x0089C000, gpio74/75 func
  // 2).
  if ((Id == 600 || Id == 601 || Id == 603 || Id == 519 || Id == 536 ||
       TextStartsWith (Name, "SM8550") || TextStartsWith (Name, "QCS8550") ||
       TextStartsWith (Name, "QCM8550")) &&
      Pad->UartBase == 0x0089C000ULL && Pad->TxGpio == 74 &&
      Pad->RxGpio == 75) {
    *Out = (PAD_CLOCK){
      .SeClockName = "gcc_qupv3_wrap2_s7_clk",
      .VoteReg     = 0x0017D010ULL,
      .VoteBits    = (1U << 11) | (1U << 0) | (1U << 1) | (1U << 2) | (1U << 3),
      .RcgBase     = 0x0011E8A0ULL,
      .UartFunc    = 2,
    };
    return TRUE;
  }

  // SM8750 / CQ8725S QUPv3_2 SE7 (uart15 @ 0x0089C000, gpio30/31 func 1).
  if ((Id == 706 || Id == 639 || Id == 618 ||
       TextStartsWith (Name, "CQ8725S") || TextStartsWith (Name, "SM8750")) &&
      Pad->UartBase == 0x0089C000ULL && Pad->TxGpio == 30 &&
      Pad->RxGpio == 31) {
    *Out = (PAD_CLOCK){
      .SeClockName = "gcc_qupv3_wrap2_s7_clk",
      .VoteReg     = 0x0017D00CULL,
      .VoteBits = (1U << 16) | (1U << 9) | (1U << 10) | (1U << 11) | (1U << 12),
      .RcgBase  = 0x0011E908ULL,
      .UartFunc = 1,
    };
    return TRUE;
  }

  return FALSE;
}

STATIC VOID
GeniUartDrainRxFifoWords (IN UINT64 UartBase)
{
  UINT32 FifoWords = RegRead32 (UartBase + 0x804) & 0x1FFFFFFU;

  while (FifoWords--) {
    (VOID)RegRead32 (UartBase + 0x780);
  }
}

STATIC VOID
GeniUartStop (IN UINT64 UartBase)
{
  if (!UartBase) {
    return;
  }
  RegWrite32 (UartBase + 0x614, 0);
  RegWrite32 (UartBase + 0x644, 0);
  if (RegRead32 (UartBase + 0x040) & 0x1000U) {
    RegWrite32 (UartBase + 0x634, 0x4U);
    for (UINTN Spin = 0; Spin < 1000; Spin++) {
      UINT32 SStatus = RegRead32 (UartBase + 0x640);
      if (SStatus & 0x08000000U) {
        RegWrite32 (UartBase + 0x648, 0x08000000U);
        GeniUartDrainRxFifoWords (UartBase);
      }
      if (SStatus & 0x10U) {
        RegWrite32 (UartBase + 0x648, SStatus);
        break;
      }
      gBS->Stall (10);
    }
    if (RegRead32 (UartBase + 0x040) & 0x1000U) {
      RegWrite32 (UartBase + 0x634, 0x2U);
      for (UINTN Spin = 0; Spin < 1000; Spin++) {
        UINT32 SStatus = RegRead32 (UartBase + 0x640);
        if (SStatus & 0x20U) {
          RegWrite32 (UartBase + 0x648, SStatus);
          break;
        }
        gBS->Stall (10);
      }
    }
  }
  if (RegRead32 (UartBase + 0x040) & 0x1U) {
    RegWrite32 (UartBase + 0x604, 0x4U);
    for (UINTN Spin = 0; Spin < 1000; Spin++) {
      UINT32 MStatus = RegRead32 (UartBase + 0x610);
      if (MStatus & 0x10U) {
        RegWrite32 (UartBase + 0x618, MStatus);
        break;
      }
      gBS->Stall (10);
    }
    if (RegRead32 (UartBase + 0x040) & 0x1U) {
      RegWrite32 (UartBase + 0x604, 0x2U);
      for (UINTN Spin = 0; Spin < 1000; Spin++) {
        UINT32 MStatus = RegRead32 (UartBase + 0x610);
        if (MStatus & 0x20U) {
          RegWrite32 (UartBase + 0x618, MStatus);
          break;
        }
        gBS->Stall (10);
      }
    }
  }
  GeniUartDrainRxFifoWords (UartBase);
  RegWrite32 (UartBase + 0x618, 0xFFFFFFFFU);
  RegWrite32 (UartBase + 0x648, 0xFFFFFFFFU);
}

STATIC BOOLEAN
GeniUartInit (
  IN CONST DT_GAMEPAD *Pad,
  IN CONST PAD_CLOCK  *Clock
)
{
  STATIC CONST CHAR8 *CONST WrapClocks[] = {
    "gcc_qupv3_wrap_2_m_ahb_clk",
    "gcc_qupv3_wrap_2_s_ahb_clk",
  };
  UINT64 Uart = Pad->UartBase;
  UINT32 FwRev;
  UINT32 RxFifoDepth;
  UINT8  UartDrv    = Pad->IsRetroid8250 ? TLMM_GPIO_16MA : TLMM_GPIO_2MA;
  UINTN  ClockId    = 0;
  UINT32 ResultFreq = 0;

  if (!mTlmm || !Clock || !Clock->VoteReg || !Clock->RcgBase) {
    return FALSE;
  }

  // Best-effort ClockDxe enable so ClockDxe votes for VDD_CX and GPLL0_OUT_EVEN
  // when available, followed by direct GCC vote + RCG programming.
  if (mClock) {
    for (UINTN Index = 0; Index < ARRAY_SIZE (WrapClocks); Index++) {
      if (!EFI_ERROR (
            mClock->GetClockID (mClock, WrapClocks[Index], &ClockId)
          )) {
        (VOID)mClock->EnableClock (mClock, ClockId);
      }
    }
    if (Clock->SeClockName && !EFI_ERROR (mClock->GetClockID (
                                mClock, Clock->SeClockName, &ClockId
                              ))) {
      (VOID)mClock->SetClockFreqHz (
        mClock, ClockId, 7372800U, CLOCK_FREQUENCY_HZ_CLOSEST, &ResultFreq
      );
      (VOID)mClock->EnableClock (mClock, ClockId);
    }
  }

  // Vote for QUPv3 wrapper AHB/core clocks and serial engine branch clock.
  RegWrite32 (Clock->VoteReg, RegRead32 (Clock->VoteReg) | Clock->VoteBits);
  gBS->Stall (50);

  // Configure RCG for 7,372,800 Hz (115200 * 64) from GPLL0_OUT_EVEN (300 MHz):
  // CFG = 0x2601 (MND dual-edge, src=GPLL0_OUT_EVEN, div=1),
  // M = 0x0180 (384), N = 0xC476 (~(15625 - 384)), D = 0xC2F6 (~15625).
  RegWrite32 (Clock->RcgBase + 0x04, 0x00002601U);
  RegWrite32 (Clock->RcgBase + 0x08, 0x00000180U);
  RegWrite32 (Clock->RcgBase + 0x0C, 0x0000C476U);
  RegWrite32 (Clock->RcgBase + 0x10, 0x0000C2F6U);
  RegWrite32 (Clock->RcgBase + 0x00, RegRead32 (Clock->RcgBase + 0x00) | 0x1U);
  for (UINTN Spin = 0; Spin < 500; Spin++) {
    if ((RegRead32 (Clock->RcgBase + 0x00) & 0x1U) == 0) {
      break;
    }
    gBS->Stall (10);
  }
  gBS->Stall (50);

  // Verify TZ loaded GENI_SE_UART (protocol 2) into this serial engine.
  FwRev = RegRead32 (Uart + 0x068);
  if (((FwRev >> 8) & 0xFFU) != 2U) {
    return FALSE;
  }

  // Route TX and RX pins to the QUPv3 serial engine in TLMM.
  (VOID)mTlmm->ConfigGpio (
    TlmmCfg (
      Pad->TxGpio, Clock->UartFunc, TLMM_GPIO_OUTPUT, TLMM_GPIO_PULL_UP, UartDrv
    ),
    TLMM_GPIO_ENABLE
  );
  (VOID)mTlmm->ConfigGpio (
    TlmmCfg (
      Pad->RxGpio, Clock->UartFunc, TLMM_GPIO_INPUT, TLMM_GPIO_PULL_UP, UartDrv
    ),
    TLMM_GPIO_ENABLE
  );

  GeniUartStop (Uart);

  // Configure FIFO mode, 4x8-bit byte packing, and 115200 8N1 (div=4, 16x).
  // Note: Do NOT write Uart + 0x000 (SE_GENI_INIT_CFG_REVISION); TZ preloads
  // SE firmware and XPU-locks the init config registers on QUPv3 UART SEs.
  RegWrite32 (Uart + 0x028, RegRead32 (Uart + 0x028) | 0x7FU);
  RegWrite32 (Uart + 0xE30, RegRead32 (Uart + 0xE30) | 0x0FU);
  RegWrite32 (Uart + 0x024, 0x7FU);
  RegWrite32 (Uart + 0x020, 0x1U);
  RegWrite32 (Uart + 0x258, 0x0U);
  RegWrite32 (Uart + 0xE18, 0x0U);
  RegWrite32 (Uart + 0x618, 0xFFFFFFFFU);
  RegWrite32 (Uart + 0x648, 0xFFFFFFFFU);
  RegWrite32 (Uart + 0xC44, 0xFFFFFFFFU);
  RegWrite32 (Uart + 0xD44, 0xFFFFFFFFU);
  RegWrite32 (Uart + 0xE1C, 0xFFFFFFFFU);

  RxFifoDepth = (RegRead32 (Uart + 0xE28) >> 16) & 0x3FU;
  RegWrite32 (Uart + 0x80C, 0x2U);
  RegWrite32 (Uart + 0x810, 0x2U);
  RegWrite32 (Uart + 0x814, (RxFifoDepth > 2U) ? (RxFifoDepth - 2U) : 0x2U);
  RegWrite32 (Uart + 0x614, 0xBFFE007FU);
  RegWrite32 (Uart + 0x644, 0x0FC03F3FU);

  RegWrite32 (Uart + 0x260, 0x0004380EU);
  RegWrite32 (Uart + 0x264, 0x000C3E0EU);
  RegWrite32 (Uart + 0x284, 0x0004380EU);
  RegWrite32 (Uart + 0x288, 0x000C3E0EU);
  RegWrite32 (Uart + 0x07C, 0x0U);
  RegWrite32 (Uart + 0x048, 0x41U);
  RegWrite32 (Uart + 0x04C, 0x41U);
  RegWrite32 (Uart + 0x22C, 0x0U);
  RegWrite32 (Uart + 0x25C, 0x2U);
  RegWrite32 (Uart + 0x268, 0x8U);
  RegWrite32 (Uart + 0x26C, 0x0U);
  // Preserve hardware reset defaults in SE_UART_RX_TRANS_CFG (notably BIT(1)
  // UART_RX_STALE_CHAR_EN), only clearing UART_RX_PAR_EN (BIT(4)), matching
  // Linux qcom_geni_serial_set_termios(). Clearing BIT(1) breaks Linux RX DMA
  // stale EOT detection on boots launched from the OpenABL menu.
  RegWrite32 (Uart + 0x280, (RegRead32 (Uart + 0x280) & ~0x10U) | 0x2U);
  RegWrite32 (Uart + 0x28C, 0x8U);
  RegWrite32 (Uart + 0x294, 0xA0U);
  RegWrite32 (Uart + 0x2A4, 0x0U);
  RegWrite32 (Uart + 0x2A8, 0x0U);
  RegWrite32 (Uart + 0x618, 0xFFFFFFFFU);
  RegWrite32 (Uart + 0x648, 0xFFFFFFFFU);

  // Start secondary engine RX (UART_START_READ = 1 << 27).
  RegWrite32 (Uart + 0x630, 0x08000000U);
  return TRUE;
}

STATIC VOID
GeniUartTx (
  IN UINT64       Uart,
  IN CONST UINT8 *Data,
  IN UINTN        Len
)
{
  if (!Uart || !Len) {
    return;
  }
  RegWrite32 (Uart + 0x618, 0xFFFFFFFFU);
  RegWrite32 (Uart + 0x270, (UINT32)Len);
  RegWrite32 (Uart + 0x600, 0x08000000U);
  for (UINTN Index = 0; Index < Len; Index += 4) {
    UINT32 Word  = 0;
    UINTN  Chunk = (Len - Index >= 4) ? 4 : (Len - Index);
    for (UINTN Byte = 0; Byte < Chunk; Byte++) {
      Word |= ((UINT32)Data[Index + Byte]) << (8 * Byte);
    }
    RegWrite32 (Uart + 0x700, Word);
  }
  for (UINTN Spin = 0; Spin < 100; Spin++) {
    if (RegRead32 (Uart + 0x610) & 0x1U) {
      break;
    }
    gBS->Stall (100);
  }
  RegWrite32 (Uart + 0x618, 0xFFFFFFFFU);
}

STATIC VOID
PadSendCmd (
  IN OUT INPUT_KEYS *Keys,
  IN UINT8           Cmd,
  IN CONST UINT8    *Payload,
  IN UINTN           PayloadLen
)
{
  UINT8 Frame[32];
  UINT8 Checksum = 0;
  UINTN Len      = 0;

  if (PayloadLen > sizeof (Frame) - 9) {
    return;
  }
  Frame[Len++] = 0xA5;
  Frame[Len++] = 0xD3;
  Frame[Len++] = 0x5A;
  Frame[Len++] = 0x3D;
  Frame[Len++] = Keys->PadSeq++;
  Frame[Len++] = Cmd;
  Frame[Len++] = (UINT8)(PayloadLen & 0xFFU);
  Frame[Len++] = (UINT8)((PayloadLen >> 8) & 0xFFU);
  for (UINTN Index = 0; Index < PayloadLen; Index++) {
    Frame[Len++] = Payload[Index];
  }
  for (UINTN Index = 4; Index < Len; Index++) {
    Checksum ^= Frame[Index];
  }
  Frame[Len++] = Checksum;
  GeniUartTx (Keys->PadConfig.UartBase, Frame, Len);
}

STATIC VOID
GeniUartDrainRx (IN OUT INPUT_KEYS *Keys)
{
  UINT64 Uart = Keys->PadConfig.UartBase;
  UINT32 SStatus;
  UINT32 FifoStatus;
  UINT32 WordCnt;

  if (!Uart) {
    return;
  }
  for (UINTN Pass = 0; Pass < 8; Pass++) {
    SStatus    = RegRead32 (Uart + 0x640);
    FifoStatus = RegRead32 (Uart + 0x804);
    WordCnt    = FifoStatus & 0x3FU;
    if (WordCnt > 0) {
      BOOLEAN LastPartial = (FifoStatus & 0x80000000U) != 0;
      UINT32  LastBytes   = (FifoStatus >> 28) & 0x7U;
      UINT32  TotalBytes  = 4U * (WordCnt - 1);

      if (LastPartial && LastBytes) {
        TotalBytes += LastBytes;
      } else {
        TotalBytes += 4U;
      }
      for (UINT32 WordIdx = 0; WordIdx < WordCnt; WordIdx++) {
        UINT32 Word  = RegRead32 (Uart + 0x780);
        UINT32 Chunk = (TotalBytes >= 4U) ? 4U : TotalBytes;
        TotalBytes -= Chunk;
        for (UINT32 Byte = 0; Byte < Chunk; Byte++) {
          UINT8 Val = (UINT8)((Word >> (8 * Byte)) & 0xFFU);
          if (Keys->PadRxLen >= sizeof (Keys->PadRxBuf)) {
            CopyMem (
              Keys->PadRxBuf, Keys->PadRxBuf + 1, sizeof (Keys->PadRxBuf) - 1
            );
            Keys->PadRxLen = sizeof (Keys->PadRxBuf) - 1;
          }
          Keys->PadRxBuf[Keys->PadRxLen++] = Val;
        }
      }
    }
    if (SStatus) {
      RegWrite32 (Uart + 0x648, SStatus);
    }
    if (WordCnt == 0) {
      break;
    }
  }
}

STATIC VOID
PadDropRxBytes (
  IN OUT INPUT_KEYS *Keys,
  IN UINTN           Count
)
{
  if (Count >= Keys->PadRxLen) {
    Keys->PadRxLen = 0;
    return;
  }
  CopyMem (Keys->PadRxBuf, Keys->PadRxBuf + Count, Keys->PadRxLen - Count);
  Keys->PadRxLen -= Count;
}

STATIC VOID
PadUpdateStatus (
  IN OUT INPUT_KEYS *Keys,
  IN CONST UINT8    *Frame,
  IN UINT16          PayloadLen
)
{
  UINT16 Btn;

  if (PayloadLen < 6) {
    return;
  }
  Btn = (UINT16)Frame[8] | ((UINT16)Frame[9] << 8);

  // Only map the digital D-Pad directions (BIT(0)..BIT(3)), which are
  // identical across all Retroid and AYN handhelds. Face buttons and analog
  // sticks are intentionally ignored.
  // [0] = INPUT_UP    (D-Pad Up,    BIT(0))
  // [1] = INPUT_DOWN  (D-Pad Down,  BIT(1))
  // [2] = INPUT_LEFT  (D-Pad Left,  BIT(2))
  // [3] = INPUT_RIGHT (D-Pad Right, BIT(3))
  Keys->PadLiveHeld[0] = (Btn & (1U << 0)) != 0;
  Keys->PadLiveHeld[1] = (Btn & (1U << 1)) != 0;
  Keys->PadLiveHeld[2] = (Btn & (1U << 2)) != 0;
  Keys->PadLiveHeld[3] = (Btn & (1U << 3)) != 0;

  if (!Keys->PadFirstFrameSeen) {
    Keys->PadFirstFrameSeen = TRUE;
    for (UINTN Index = 0; Index < 4; Index++) {
      Keys->PadBtn[Index].HeldAtStart = Keys->PadLiveHeld[Index];
      Keys->PadBtn[Index].PrevHeld    = Keys->PadLiveHeld[Index];
    }
  }
}

STATIC VOID EFIAPI
GamepadTimerDrainCb (
  IN EFI_EVENT Event,
  IN VOID     *Context
)
{
  INPUT_KEYS *Keys = Context;

  (VOID)Event;
  if (!Keys || !Keys->PadInitDone || Keys->PadStep == 99 ||
      !Keys->PadConfig.UartBase) {
    return;
  }
  GeniUartDrainRx (Keys);
}

#define BTN_RELEASE_DEBOUNCE_MS 18ULL
#define PAD_REPEAT_DELAY_MS     380ULL
#define PAD_MIN_REPEAT_FRAMES   10U
#define PAD_MIN_RELEASE_FRAMES  2U

STATIC BOOLEAN
PollLevelButton (
  IN OUT LEVEL_BTN *Btn,
  IN BOOLEAN        Held,
  IN INPUT          Key,
  IN UINT64         Now,
  IN UINT64         DebounceMs,
  IN BOOLEAN        IsPadFrame,
  OUT INPUT        *Out
);

STATIC VOID
EmitGamepadButtons (
  IN OUT INPUT_KEYS   *Keys,
  IN UINT64            Now,
  IN BOOLEAN           IsPadFrame,
  IN OUT INPUT_EVENTS *Out
)
{
  STATIC CONST INPUT PadMap[4] = {INPUT_UP, INPUT_DOWN, INPUT_LEFT,
                                  INPUT_RIGHT};
  INPUT              Decoded;

  for (UINTN Index = 0; Index < 4; Index++) {
    if (PollLevelButton (
          &Keys->PadBtn[Index], Keys->PadLiveHeld[Index], PadMap[Index], Now,
          BTN_RELEASE_DEBOUNCE_MS, IsPadFrame, &Decoded
        )) {
      (VOID)VecPush (Out, Decoded);
    }
  }
}

STATIC VOID
GamepadParseRx (
  IN OUT INPUT_KEYS   *Keys,
  IN UINT64            Now,
  OUT BOOLEAN         *SawVersion,
  OUT BOOLEAN         *SawStatus,
  IN OUT INPUT_EVENTS *Out
)
{
  *SawVersion = FALSE;
  *SawStatus  = FALSE;
  while (Keys->PadRxLen >= 9) {
    UINT16 PayloadLen;
    UINTN  FrameLen;
    UINT8  Checksum = 0;

    if (Keys->PadRxBuf[0] != 0xA5 || Keys->PadRxBuf[1] != 0xD3 ||
        Keys->PadRxBuf[2] != 0x5A || Keys->PadRxBuf[3] != 0x3D) {
      PadDropRxBytes (Keys, 1);
      continue;
    }
    PayloadLen = (UINT16)Keys->PadRxBuf[6] | ((UINT16)Keys->PadRxBuf[7] << 8);
    if (PayloadLen > 64) {
      PadDropRxBytes (Keys, 4);
      continue;
    }
    FrameLen = 9U + PayloadLen;
    if (Keys->PadRxLen < FrameLen) {
      break;
    }
    for (UINTN Index = 4; Index < FrameLen - 1; Index++) {
      Checksum ^= Keys->PadRxBuf[Index];
    }
    if (Checksum != Keys->PadRxBuf[FrameLen - 1]) {
      PadDropRxBytes (Keys, 4);
      continue;
    }
    if (Keys->PadRxBuf[5] == 0x01 && PayloadLen >= 1 &&
        Keys->PadRxBuf[8] == 0x02) {
      *SawVersion = TRUE;
    } else if (Keys->PadRxBuf[5] == 0x02) {
      Keys->PadActive = TRUE;
      PadUpdateStatus (Keys, Keys->PadRxBuf, PayloadLen);
      EmitGamepadButtons (Keys, Now, TRUE, Out);
      *SawStatus = TRUE;
    }
    PadDropRxBytes (Keys, FrameLen);
  }
}

STATIC VOID
PollGamepad (
  IN OUT INPUT_KEYS   *Keys,
  IN UINT64            Now,
  IN OUT INPUT_EVENTS *Out
)
{
  STATIC CONST UINT8 Cmd0701[]       = {0x07, 0x01};
  STATIC CONST UINT8 Cmd06[]         = {0x06};
  STATIC CONST UINT8 CmdVer[]        = {0x02};
  STATIC CONST UINT8 CmdPar8250[]    = {0x05, 0x01, 0x00, 0x00, 0x00,
                                        0x28, 0x00, 0x00, 0x00, 0x07};
  STATIC CONST UINT8 CmdParRsinput[] = {0x05, 0x01, 0x00, 0x00, 0x00,
                                        0x0A, 0x00, 0x00, 0x00, 0x02};
  BOOLEAN            SawVersion      = FALSE;
  BOOLEAN            SawStatus       = FALSE;
  EFI_TPL            OldTpl;

  if (!Keys->PadConfigured) {
    return;
  }

  if (!Keys->PadInitDone) {
    PAD_CLOCK Clock;
    EFI_EVENT TimerEvent = NULL;

    EnsurePadProtocols ();
    Keys->PadInitDone = TRUE;
    if (!GamepadClockOf (&Keys->PadConfig, &Clock) ||
        !GeniUartInit (&Keys->PadConfig, &Clock)) {
      Keys->PadStep = 99;
      return;
    }
    // Drain the 16-word QUPv3 GENI RX FIFO at TPL_CALLBACK every 4 ms so slow
    // rotated Gop->Blt UI redraws and BlockIo reads on SM8550/SM8750 never
    // overflow the hardware UART FIFO and skip/corrupt D-Pad press or release
    // packets.
    if (gBS && !EFI_ERROR (gBS->CreateEvent (
                 EVT_TIMER | EVT_NOTIFY_SIGNAL, TPL_CALLBACK,
                 GamepadTimerDrainCb, Keys, &TimerEvent
               ))) {
      if (!EFI_ERROR (gBS->SetTimer (TimerEvent, TimerPeriodic, 20000ULL))) {
        Keys->PadTimerEvent = TimerEvent;
      } else {
        (VOID)gBS->CloseEvent (TimerEvent);
      }
    }
    PadGpioOut (Keys->PadConfig.VddGpio, TLMM_GPIO_HIGH);
    PadGpioOut (Keys->PadConfig.BootGpio, TLMM_GPIO_LOW);
    PadGpioOut (Keys->PadConfig.EnGpio, TLMM_GPIO_LOW);
    PadGpioOut (Keys->PadConfig.RstGpio, TLMM_GPIO_LOW);
    Keys->PadStep       = 1;
    Keys->PadNextMs     = Now + 100;
    Keys->PadLastPollMs = Now;
    return;
  }

  if (Keys->PadStep == 99 || !Keys->PadConfig.UartBase) {
    return;
  }

  Keys->PadLastPollMs = Now;

  OldTpl = gBS ? gBS->RaiseTPL (TPL_CALLBACK) : 0;
  GeniUartDrainRx (Keys);
  GamepadParseRx (Keys, Now, &SawVersion, &SawStatus, Out);
  if (gBS) {
    gBS->RestoreTPL (OldTpl);
  }

  switch (Keys->PadStep) {
  case 1:
    if (Now >= Keys->PadNextMs) {
      OldTpl = gBS ? gBS->RaiseTPL (TPL_CALLBACK) : 0;
      PadGpioOut (Keys->PadConfig.EnGpio, TLMM_GPIO_HIGH);
      PadGpioOut (Keys->PadConfig.RstGpio, TLMM_GPIO_HIGH);
      Keys->PadRxLen  = 0;
      Keys->PadSeq    = 0;
      Keys->PadStep   = Keys->PadConfig.IsRetroid8250 ? 10 : 2;
      Keys->PadNextMs = Now + (Keys->PadConfig.IsRetroid8250 ? 150 : 200);
      if (gBS) {
        gBS->RestoreTPL (OldTpl);
      }
    }
    break;
  case 2:
    if (Now >= Keys->PadNextMs) {
      OldTpl         = gBS ? gBS->RaiseTPL (TPL_CALLBACK) : 0;
      Keys->PadRxLen = 0;
      if (gBS) {
        gBS->RestoreTPL (OldTpl);
      }
      PadSendCmd (Keys, 0x01, CmdVer, sizeof (CmdVer));
      Keys->PadStep   = 3;
      Keys->PadNextMs = Now + 80;
    }
    break;
  case 3:
    if (SawVersion || Keys->PadActive || Now >= Keys->PadNextMs) {
      PadSendCmd (Keys, 0x01, CmdParRsinput, sizeof (CmdParRsinput));
      Keys->PadActive = TRUE;
      Keys->PadStep   = 20;
    }
    break;
  case 10:
    if (Now >= Keys->PadNextMs) {
      PadSendCmd (Keys, 0x01, Cmd0701, sizeof (Cmd0701));
      Keys->PadStep   = 11;
      Keys->PadNextMs = Now + 100;
    }
    break;
  case 11:
    if (Now >= Keys->PadNextMs) {
      PadSendCmd (Keys, 0x01, Cmd06, sizeof (Cmd06));
      Keys->PadStep   = 12;
      Keys->PadNextMs = Now + 100;
    }
    break;
  case 12:
    if (Now >= Keys->PadNextMs) {
      PadSendCmd (Keys, 0x01, CmdVer, sizeof (CmdVer));
      Keys->PadStep   = 13;
      Keys->PadNextMs = Now + 100;
    }
    break;
  case 13:
    if (Now >= Keys->PadNextMs) {
      PadSendCmd (Keys, 0x01, CmdPar8250, sizeof (CmdPar8250));
      Keys->PadStep   = 14;
      Keys->PadNextMs = Now + 100;
    }
    break;
  case 14:
    if (Now >= Keys->PadNextMs) {
      PadSendCmd (Keys, 0x01, Cmd06, sizeof (Cmd06));
      Keys->PadStep   = 15;
      Keys->PadNextMs = Now + 100;
    }
    break;
  case 15:
    if (Now >= Keys->PadNextMs) {
      PadSendCmd (Keys, 0x01, CmdVer, sizeof (CmdVer));
      Keys->PadActive = TRUE;
      Keys->PadStep   = 20;
    }
    break;
  case 20:
  default:
    break;
  }

  // Only advance release debounce timers on idle polls; never fire synthetic
  // key-repeats without a fresh MCU status packet.
  if (Keys->PadActive && !SawStatus) {
    EmitGamepadButtons (Keys, Now, FALSE, Out);
  }
}

VOID
InputKeysClose (IN OUT INPUT_KEYS *Keys)
{
  if (Keys->PadTimerEvent) {
    if (gBS) {
      (VOID)gBS->SetTimer ((EFI_EVENT)Keys->PadTimerEvent, TimerCancel, 0);
      (VOID)gBS->CloseEvent ((EFI_EVENT)Keys->PadTimerEvent);
    }
    Keys->PadTimerEvent = NULL;
  }
  if (!Keys->PadInitDone || Keys->PadStep == 99 || !Keys->PadConfig.UartBase) {
    return;
  }
  PadGpioOut (Keys->PadConfig.EnGpio, TLMM_GPIO_LOW);
  PadGpioOut (Keys->PadConfig.RstGpio, TLMM_GPIO_LOW);
  gBS->Stall (1000);
  GeniUartStop (Keys->PadConfig.UartBase);
  Keys->PadActive = FALSE;
  Keys->PadStep   = 99;
}

VOID
InputKeysConfigureGamepad (
  IN OUT INPUT_KEYS   *Keys,
  IN CONST DT_GAMEPAD *Pad OPTIONAL
)
{
  if (!Pad) {
    InputKeysClose (Keys);
    Keys->PadConfigured = FALSE;
    Keys->PadConfig     = (DT_GAMEPAD){0};
    Keys->PadInitDone   = FALSE;
    return;
  }
  if (Keys->PadConfigured &&
      CompareMem (&Keys->PadConfig, Pad, sizeof (*Pad)) == 0) {
    return;
  }
  InputKeysClose (Keys);
  Keys->PadConfigured     = TRUE;
  Keys->PadConfig         = *Pad;
  Keys->PadInitDone       = FALSE;
  Keys->PadActive         = FALSE;
  Keys->PadFirstFrameSeen = FALSE;
  Keys->PadStep           = 0;
  Keys->PadAttempts       = 0;
  Keys->PadSeq            = 0;
  Keys->PadRxLen          = 0;
  for (UINTN Index = 0; Index < 4; Index++) {
    Keys->PadLiveHeld[Index] = FALSE;
    Keys->PadBtn[Index]      = (LEVEL_BTN){0};
  }
}

STATIC BOOLEAN
PollLevelButton (
  IN OUT LEVEL_BTN *Btn,
  IN BOOLEAN        Held,
  IN INPUT          Key,
  IN UINT64         Now,
  IN UINT64         DebounceMs,
  IN BOOLEAN        IsPadFrame,
  OUT INPUT        *Out
)
{
  UINT64 Tick = Now ? Now : 1;

  if (Btn->HeldAtStart) {
    if (!Held) {
      if (IsPadFrame) {
        Btn->ReleaseFrames++;
      }
      if (DebounceMs == 0 ||
          (IsPadFrame && Btn->ReleaseFrames >= PAD_MIN_RELEASE_FRAMES)) {
        Btn->HeldAtStart   = FALSE;
        Btn->PrevHeld      = FALSE;
        Btn->HeldFrames    = 0;
        Btn->ReleaseFrames = 0;
        Btn->ReleaseMs     = 0;
      } else if (Btn->ReleaseMs == 0) {
        Btn->ReleaseMs = Tick;
      } else if (Tick - Btn->ReleaseMs >= DebounceMs) {
        Btn->HeldAtStart   = FALSE;
        Btn->PrevHeld      = FALSE;
        Btn->HeldFrames    = 0;
        Btn->ReleaseFrames = 0;
        Btn->ReleaseMs     = 0;
      }
    } else {
      Btn->ReleaseFrames = 0;
      Btn->ReleaseMs     = 0;
    }
    return FALSE;
  }

  if (Held) {
    Btn->ReleaseFrames = 0;
    Btn->ReleaseMs     = 0;
    if (IsPadFrame) {
      Btn->HeldFrames++;
    }
    if (!Btn->PrevHeld) {
      Btn->PrevHeld    = TRUE;
      Btn->HeldFrames  = IsPadFrame ? 1U : 0U;
      Btn->HoldStartMs = Tick;
      Btn->LastEmitMs  = Tick;
      *Out             = Key;
      return TRUE;
    }
    if ((Key == INPUT_UP || Key == INPUT_DOWN) &&
        (!IsPadFrame || Btn->HeldFrames >= PAD_MIN_REPEAT_FRAMES) &&
        Tick - Btn->HoldStartMs >=
          (IsPadFrame ? PAD_REPEAT_DELAY_MS : KEY_REPEAT_DELAY_MS) &&
        Tick - Btn->LastEmitMs >= KEY_REPEAT_EVERY_MS) {
      // On UART gamepads, only emit auto-repeats when driven by a fresh MCU
      // status packet (IsPadFrame == TRUE), never on an idle poll across a UI
      // redraw stall.
      if (Btn->HeldFrames == 0 || IsPadFrame) {
        Btn->LastEmitMs = Tick;
        *Out            = Key;
        return TRUE;
      }
    }
    return FALSE;
  }

  if (Btn->PrevHeld) {
    if (IsPadFrame) {
      Btn->ReleaseFrames++;
    }
    if (DebounceMs == 0 ||
        (IsPadFrame && Btn->ReleaseFrames >= PAD_MIN_RELEASE_FRAMES)) {
      Btn->PrevHeld      = FALSE;
      Btn->HeldFrames    = 0;
      Btn->ReleaseFrames = 0;
      Btn->ReleaseMs     = 0;
    } else if (Btn->ReleaseMs == 0) {
      Btn->ReleaseMs = Tick;
    } else if (Tick - Btn->ReleaseMs >= DebounceMs) {
      Btn->PrevHeld      = FALSE;
      Btn->HeldFrames    = 0;
      Btn->ReleaseFrames = 0;
      Btn->ReleaseMs     = 0;
    }
  }
  return FALSE;
}

// Reads the next key the UI uses, skipping others. Returns FALSE when none
// is waiting, the read fails, or the character is a UTF-16 surrogate.
STATIC BOOLEAN
ReadKey (OUT INPUT *Out)
{
  EFI_INPUT_KEY Key;

  if (!gST->ConIn) {
    return FALSE;
  }
  for (;;) {
    if (gST->ConIn->ReadKeyStroke (gST->ConIn, &Key) != EFI_SUCCESS) {
      return FALSE;
    }
    if (Key.ScanCode != SCAN_NULL) {
      switch (Key.ScanCode) {
      case SCAN_UP:
      case SCAN_VOLUME_UP:
        *Out = INPUT_UP;
        return TRUE;
      case SCAN_DOWN:
      case SCAN_VOLUME_DOWN:
        *Out = INPUT_DOWN;
        return TRUE;
      case SCAN_LEFT:
        *Out = INPUT_LEFT;
        return TRUE;
      case SCAN_RIGHT:
        *Out = INPUT_RIGHT;
        return TRUE;
      case SCAN_ESC:
        *Out = INPUT_BACK;
        return TRUE;
      // Qualcomm keypad drivers report the power key as SCAN_SUSPEND.
      case SCAN_SUSPEND:
        *Out = INPUT_SELECT;
        return TRUE;
      }
      continue;
    }
    if (Key.UnicodeChar >= 0xD800 && Key.UnicodeChar <= 0xDFFF) {
      return FALSE;
    }
    switch (Key.UnicodeChar) {
    case '\r':
    case ' ':
      *Out = INPUT_SELECT;
      return TRUE;
    case 8:
      *Out = INPUT_BACK;
      return TRUE;
    }
  }
}

// Resets the input after a read. Qualcomm's keypad reports a press once;
// after a reset it reports a key still down again, which is how a held key
// is seen. Qualcomm's menu resets after each read for the same reason.
STATIC VOID
ResetKeys (VOID)
{
  (VOID)gST->ConIn->Reset (gST->ConIn, FALSE);
}

BOOLEAN
InputKeysHeldAtStart (
  IN OUT INPUT_KEYS *Keys,
  IN UINT64          Now
)
{
  INPUT Key;

  if (!ReadKey (&Key)) {
    return FALSE;
  }
  ResetKeys ();
  KeysMute (&Keys->Decoder, Key, Now);
  return TRUE;
}

VOID
InputKeysPoll (
  IN OUT INPUT_KEYS   *Keys,
  IN UINT64            Now,
  IN OUT INPUT_EVENTS *Out
)
{
  INPUT   Key;
  INPUT   Decoded;
  BOOLEAN Any = FALSE;

  while (ReadKey (&Key)) {
    Any = TRUE;
    // The input is lost if memory runs out.
    if (KeysPress (&Keys->Decoder, Key, Now, &Decoded)) {
      // Swapped after the decoder, which keeps the key as read, so a key
      // muted at startup stays muted.
      if (Keys->Reverse && (Decoded == INPUT_UP || Decoded == INPUT_DOWN)) {
        Decoded = Decoded == INPUT_UP ? INPUT_DOWN : INPUT_UP;
      }
      (VOID)VecPush (Out, Decoded);
    }
  }
  if (Any) {
    ResetKeys ();
  } else {
    KeysIdle (&Keys->Decoder, Now);
  }
  PollGamepad (Keys, Now, Out);
}

VOID
InputKeysAfterBusy (
  IN OUT INPUT_KEYS *Keys,
  IN UINT64          Now
)
{
  EFI_TPL OldTpl;

  if (Keys->Decoder.Held) {
    KeysMute (&Keys->Decoder, Keys->Decoder.Key, Now);
  }
  if (Keys->PadActive && Keys->PadConfig.UartBase) {
    OldTpl = gBS ? gBS->RaiseTPL (TPL_CALLBACK) : 0;
    GeniUartDrainRx (Keys);
    Keys->PadRxLen      = 0;
    Keys->PadLastPollMs = Now;
    if (gBS) {
      gBS->RestoreTPL (OldTpl);
    }
  }
}

/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026-present Open Handheld Collective
 *   https://github.com/OpenHandheldCollective
 */

/**
  UpdateScreen - the screens shown while the boot installs a firmware
  update.
*/

#include "Menu/Menu.h"

#include "Base/Memory.h"
#include "Base/Print.h"
#include "Base/Text.h"
#include "Gfx/Gfx.h"
#include "Efi/Efi.h"
#include "Efi/Display.h"
#include "Efi/Qcom.h"
#include "Ui/Lang.h"

extern CONST UINT8 gOablAssetFont[];
extern CONST UINTN gOablAssetFontSize;
extern CONST UINT8 gOablAssetFontCjk[];
extern CONST UINTN gOablAssetFontCjkSize;

// The panel, its rotation, and a canvas the size of the upright screen.
typedef struct _SCREEN_STATE {
  DISPLAY Display;
  UINT16  Degrees;
  CANVAS  Canvas;
  UINT32 *Px, *Scratch;
} SCREEN_STATE;

// Present's output callback has no context, so the display is kept here.
STATIC DISPLAY *mOut;

STATIC VOID
PresentOut (
  IN CONST UINT32 *Px,
  IN UINT32        Stride,
  IN UINT32        X,
  IN UINT32        Y,
  IN UINT32        W,
  IN UINT32        H
)
{
  DisplayBlit (mOut, Px, Stride, X, Y, W, H);
}

// Copies the canvas to the panel, rotated.
STATIC VOID
ShowFrame (IN OUT SCREEN_STATE *Screen)
{
  mOut = &Screen->Display;
  Present (&Screen->Canvas, Screen->Degrees, Screen->Scratch, PresentOut);
}

STATIC VOID
ScreenFree (IN OUT SCREEN_STATE *Screen)
{
  FreePool (Screen->Px);
  FreePool (Screen->Scratch);
  Screen->Px = Screen->Scratch = NULL;
}

// Opens the panel and a canvas the size of the upright screen, turned as
// the menu would be. Size gets the panel's size and turn, for the log.
STATIC BOOLEAN
ScreenOpen (
  IN CONST MENU_BOOT_CONTEXT *Ctx,
  OUT SCREEN_STATE           *Screen,
  OUT CHAR8                  *Size,
  IN UINTN                    SizeCap
)
{
  EFI_STATUS Status;
  UINTN      PanelW;
  UINTN      PanelH;
  UINT32     LogicalW;
  UINT32     LogicalH;
  UINT16     PanelRotation;
  UINT16     FirmwareRotation = 0;

  ZeroMem (Screen, sizeof (*Screen));
  Status = DisplayOpenPanel (&Screen->Display);
  if (EFI_ERROR (Status)) {
    MenuLog (
      "firmware update: no graphics output: %s", MENU_STATUS (Status)
    );
    return FALSE;
  }
  DisplaySize (&Screen->Display, &PanelW, &PanelH);
  // Rotate as the menu would: the model's rotation or the tall panel
  // default, plus the firmware's own rotation.
  if (Ctx->ModelRotation == ROTATION_NONE && PanelH > PanelW) {
    PanelRotation = QcomPortraitPanelRotation ();
  } else if (Ctx->Rotation == ROTATION_AUTO) {
    PanelRotation =
      (Ctx->ModelRotation == ROTATION_NONE ? 0 : Ctx->ModelRotation) % 360;
  } else {
    PanelRotation = Ctx->Rotation % 360;
  }
  if (Ctx->ModelRotation != ROTATION_NONE) {
    QcomClearPanelTurn ();
  }
  QcomFirmwarePanelRotation (PanelW, PanelH, &FirmwareRotation);
  Screen->Degrees = (UINT16)((PanelRotation + FirmwareRotation) % 360);
  LogicalSize (
    (UINT32)PanelW, (UINT32)PanelH, Screen->Degrees, &LogicalW, &LogicalH
  );
  Screen->Px      = AllocatePool ((UINTN)LogicalW * LogicalH * 4);
  Screen->Scratch = AllocatePool ((UINTN)PanelW * PanelH * 4);
  if (!Screen->Px || !Screen->Scratch) {
    ScreenFree (Screen);
    return FALSE;
  }
  CanvasInit (&Screen->Canvas, Screen->Px, (INT32)LogicalW, (INT32)LogicalH);
  SPrint (
    Size, SizeCap, "%llux%llu, turned %u\xc2\xb0", (UINT64)PanelW,
    (UINT64)PanelH, Screen->Degrees
  );
  return TRUE;
}

// Draws String centred across the canvas with its baseline at Y, shrunk to
// fit 90% of the width.
STATIC VOID
DrawCentred (
  IN OUT CANVAS  *Canvas,
  IN float        Y,
  IN float        Em,
  IN FONT_WEIGHT  Weight,
  IN CONST CHAR8 *String,
  IN UINT32       Color
)
{
  float W   = TextAdvance (Em, Weight, String);
  float Max = (float)Canvas->W * 0.9f;

  if (W > Max) {
    Em *= Max / W;
    W = Max;
  }
  DrawText (
    Canvas, ((float)Canvas->W - W) / 2.0f, Y, Em, Weight, String, Color
  );
}

// How long each update screen stays up at least. Writing abl takes about a
// second, so without a wait the screen that says it's being installed
// would hardly show.
#define UPDATE_INSTALLING_MS 3000
#define UPDATE_DONE_MS       3000
#define UPDATE_FAILED_MS     8000

// When the installing screen went up, 0 if it hasn't.
STATIC UINT64 mInstallingShownMs;

VOID
MenuUpdateScreen (
  IN CONST MENU_BOOT_CONTEXT *Ctx,
  IN MENU_UPDATE_REASON       Reason,
  IN CONST CHAR8             *Version,
  IN CONST CHAR8             *Why
)
{
  BOOLEAN Failed =
    Reason != MENU_UPDATE_INSTALLING && Reason != MENU_UPDATE_DONE;
  SCREEN_STATE Screen;
  CHAR8        Size[64];
  CHAR8        Title[128];
  CONST CHAR8 *Cause = NULL;
  CONST CHAR8 *Detail;
  float        H;
  float        Em;
  float        Y;

  // Keep the installing screen up long enough to read.
  if (Reason != MENU_UPDATE_INSTALLING && mInstallingShownMs) {
    UINT64 Shown = ClockNowMs () - mInstallingShownMs;

    if (Shown < UPDATE_INSTALLING_MS) {
      gBS->Stall ((UINTN)(UPDATE_INSTALLING_MS - Shown) * 1000);
    }
    mInstallingShownMs = 0;
  }
  if (!ScreenOpen (Ctx, &Screen, Size, sizeof (Size))) {
    return;
  }
  LangSet (Ctx->Language);
  switch (Reason) {
  case MENU_UPDATE_INSTALLING:
  case MENU_UPDATE_DONE:
    break;
  case MENU_UPDATE_TOO_LARGE:
    Cause = gStrings->UpdateTooLarge;
    break;
  case MENU_UPDATE_WRONG_DEVICE:
    Cause = gStrings->UpdateWrongDevice;
    break;
  case MENU_UPDATE_DAMAGED:
    Cause = gStrings->UpdateDamaged;
    break;
  default:
    Cause = gStrings->UpdateNotWritten;
    break;
  }
  if (Failed) {
    AsciiStrCopy (Title, sizeof (Title), gStrings->UpdateFailed);
    Detail = gStrings->UpdateCopyAgain;
  } else if (Reason == MENU_UPDATE_DONE) {
    LangFill (Title, sizeof (Title), gStrings->UpdatedOpenAbl, &Version, 1);
    Detail = gStrings->UpdateRestarting;
  } else {
    LangFill (Title, sizeof (Title), gStrings->UpdatingOpenAbl, &Version, 1);
    Detail = gStrings->DontTurnOff;
  }
  FillRect (
    &Screen.Canvas, 0, 0, Screen.Canvas.W, Screen.Canvas.H, 0x000000, 255
  );
  if (FontLoad (gOablAssetFont, gOablAssetFontSize)) {
    // CJK glyphs, after the font's own.
    FontAddFallback (gOablAssetFontCjk, gOablAssetFontCjkSize);
    H = (float)Screen.Canvas.H;
    // Capitals 5% of the screen tall, at least 18 pixels.
    Em = (H * 0.05f < 18.0f ? 18.0f : H * 0.05f) / FontCapHeight (1.0f);
    Y  = Failed ? H * 0.40f : H * 0.47f;
    DrawCentred (
      &Screen.Canvas, Y, Em, FONT_WEIGHT_MEDIUM, Title,
      Failed ? 0xFF5555 : 0xFFFFFF
    );
    if (Cause) {
      Y += Em * 1.4f;
      DrawCentred (
        &Screen.Canvas, Y, Em * 0.7f, FONT_WEIGHT_REGULAR, Cause, 0xFFFFFF
      );
      // The details are in English, like the log.
      if (Why && Why[0]) {
        Y += Em * 1.0f;
        DrawCentred (
          &Screen.Canvas, Y, Em * 0.55f, FONT_WEIGHT_REGULAR, Why, 0x999999
        );
      }
    }
    Y += Em * 1.4f;
    DrawCentred (
      &Screen.Canvas, Y, Em * 0.7f, FONT_WEIGHT_REGULAR, Detail,
      Reason == MENU_UPDATE_INSTALLING ? 0xFF5555 : 0xFFFFFF
    );
  }
  ShowFrame (&Screen);
  ScreenFree (&Screen);
  if (Failed) {
    MenuLog (
      "firmware update: the failure screen is up for %u s (%s)",
      UPDATE_FAILED_MS / 1000, Size
    );
    gBS->Stall (UPDATE_FAILED_MS * 1000);
  } else if (Reason == MENU_UPDATE_DONE) {
    MenuLog ("firmware update: the installed screen is up (%s)", Size);
    gBS->Stall (UPDATE_DONE_MS * 1000);
  } else {
    MenuLog ("firmware update: the installing screen is up (%s)", Size);
    mInstallingShownMs = ClockNowMs ();
    if (!mInstallingShownMs) {
      mInstallingShownMs = 1;
    }
  }
}

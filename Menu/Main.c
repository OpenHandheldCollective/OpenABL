/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026-present Open Handheld Collective
 *   https://github.com/OpenHandheldCollective
 */

/**
  Main - entry point of the OpenABL menu program.

  The ABL starts us with its menu-host protocol installed: FLAG_EARLY
  patches XBL's drivers and stays loaded, FLAG_MAIN runs the whole boot.
*/

#include "Menu/Menu.h"

#include "Base/Memory.h"
#include "Base/Print.h"
#include "Base/Text.h"
#include "Core/BootDecision.h"
#include "Core/Soc.h"
#include "Core/UsbHostRegs.h"
#include "Efi/Abl.h"
#include "Efi/Efi.h"
#include "Efi/DefaultFiles.h"
#include "Efi/DisplayHandover.h"
#include "Efi/Handover.h"
#include "Efi/Input.h"
#include "Efi/Qcom.h"
#include "Efi/Quirks.h"
#include "Efi/RtVars.h"
#include "Efi/UsbHost.h"
#include "Efi/Files.h"
#include "Core/FwUpdate.h"
#include "Efi/FwUpdate.h"
#include "Boot/Bli.h"
#include "Boot/Booter.h"
#include "Core/Bls.h"

MENU_HOST gMenuHost;
BOOLEAN   gMenuHostSet;
BOOLEAN   gFastbootUp;
BOOLEAN   gUsbLive;

VOID
MenuLog (
  IN CONST CHAR8 *Fmt,
  ...
)
{
  OABL_STRING Line = {0};
  va_list     Args;

  if (!gMenuHostSet) {
    return;
  }
  StringAppend (&Line, "openabl-menu: ");
  va_start (Args, Fmt);
  StringVPrint (&Line, Fmt, Args);
  va_end (Args);
  MenuHostLog (&gMenuHost, StringGet (&Line));
  StringFree (&Line);
}

STATIC VOID
LogToSink (
  IN VOID        *Context OPTIONAL,
  IN CONST CHAR8 *Line
)
{
  (VOID)Context;
  MenuLog ("%s", Line);
  // Mirror the log to the serial console when the boot log is on screen.
  if (SerialOnScreen ()) {
    SerialLog ("%s", Line);
  }
}

CONST LOG_SINK gMenuEfiLog = {LogToSink, NULL};

CONST CHAR8 *
MenuStatus (
  IN EFI_STATUS Status,
  OUT CHAR8     Out[MENU_STATUS_SIZE]
)
{
  SPrint (
    Out, MENU_STATUS_SIZE, "%s%llu", EFI_ERROR (Status) ? "error " : "",
    (UINT64)(Status & 0xffff)
  );
  return Out;
}

// Booting

STATIC BOOLEAN
BootContextOf (
  IN CONST MENU_HOST    *Host,
  OUT MENU_BOOT_CONTEXT *Ctx
)
{
  MENU_HOST_STATE State;
  SETTINGS_CAPS   Caps;

  if (EFI_ERROR (MenuHostState (Host, &State))) {
    return FALSE;
  }
  Caps = MenuCapsOf (&State);
  *Ctx = (MENU_BOOT_CONTEXT){
    .Host          = Host,
    .Source        = State.Settings.BootSource,
    .CfwOnInternal = Caps.CfwOnInternal,
    .AltVolumeBoot = State.AltVolumeBoot,
    .DevMode       = State.Settings.AblMode == ABL_MODE_VERBOSE,
    .VmEnabled     = (State.Flags & OPENABL_MENU_STATE_VM_ENABLED) != 0,
    .Rotation      = State.Settings.Rotation,
    .ModelRotation = State.Settings.ModelRotation,
    .Language      = State.Settings.Language,
  };
  AsciiStrCopy (Ctx->Model, sizeof (Ctx->Model), State.Settings.Model);
  AsciiStrCopy (Ctx->Version, sizeof (Ctx->Version), MENU_VERSION);
  if (State.Version[0]) {
    CHAR8 *Version = MenuHostText (State.Version, sizeof (State.Version));

    if (Version) {
      AsciiStrCopy (Ctx->Version, sizeof (Ctx->Version), Version);
      FreePool (Version);
    }
  }
  return TRUE;
}

VOID
MenuBootVolumes (
  IN CONST MENU_BOOT_CONTEXT *Ctx,
  OUT EFI_HANDLE            **Volumes,
  OUT UINTN                  *Count
)
{
  VOLUMES_HANDLE_LIST Handles = {0};

  VolumesAllowed (
    Ctx->Source, Ctx->CfwOnInternal, Ctx->AltVolumeBoot, &Handles
  );
  *Volumes = Handles.Items;
  *Count   = Handles.Count;
}

// Applies the OS's saved variable changes (Efi/RtVars.h) from the allowed
// drives. Storage must be ready, and anything that reads variables comes
// after.
STATIC VOID
VariablesFromOs (IN CONST MENU_BOOT_CONTEXT *Ctx)
{
  EFI_HANDLE *Volumes;
  UINTN       Count;

  MenuBootVolumes (Ctx, &Volumes, &Count);
  RtVarsApply (Volumes, Count, gMenuEfiLog);
  FreePool (Volumes);
}

// Sets up Keymaster, installs the model's devicetree and reclaims memory
// just before an image starts. If it returns, ReturnedToMenu reserves XBL's
// staging region again.
STATIC VOID
HandoverBefore (
  IN CONST MENU_BOOT_CONTEXT *Ctx,
  IN EFI_HANDLE               Fs,
  IN BOOLEAN                  OwnDevicetree
)
{
  HANDOVER_PREPARE Prepare = {
    .Fs            = Fs,
    .OwnDevicetree = OwnDevicetree,
    .Model         = Ctx->Model,
    .DevMode       = Ctx->DevMode,
    .Vm            = Ctx->VmEnabled,
    .Version       = Ctx->Version,
  };

  // Runtime variables first, before anything else talks to TrustZone.
  HandoverVariables (Fs, gMenuEfiLog);
  // Lets Linux use Android's storage keys. Once per boot; the ABL skips it
  // on a locked device, and a failure only costs that.
  MenuHostAction (Ctx->Host, OPENABL_MENU_ACTION_NATIVE_KEYMASTER);
  HandoverPrepare (&Prepare, gMenuEfiLog);
}

STATIC VOID
FilesBeforeStart (
  IN VOID      *Context,
  IN EFI_HANDLE Fs
)
{
  HandoverBefore (Context, Fs, FALSE);
}

STATIC VOID
ReturnedToMenu (IN VOID *Context)
{
  (VOID)Context;
  // The image may have changed the drives.
  BootEntriesForget ();
  HandoverBootReturned (gMenuEfiLog);
}

STATIC VOID
FilesLog (
  IN VOID        *Context,
  IN CONST CHAR8 *Line
)
{
  (VOID)Context;
  MenuLog ("%s", Line);
}

STATIC DEFAULT_FILES_HOST
FilesHost (IN CONST MENU_BOOT_CONTEXT *Ctx)
{
  return (DEFAULT_FILES_HOST){FilesBeforeStart, ReturnedToMenu, FilesLog,
                              (VOID *)Ctx};
}

// Returns none. The model's devicetree is installed in BeforeStart, from
// the image's drive.
STATIC BOOLEAN
StdModelDevicetree (
  IN VOID         *Context,
  OUT OABL_BUFFER *Out
)
{
  (VOID)Context;
  (VOID)Out;
  return FALSE;
}

STATIC VOID
StdBeforeStart (
  IN VOID      *Context,
  IN EFI_HANDLE Fs,
  IN BOOLEAN    OwnDevicetree
)
{
  HandoverBefore (Context, Fs, OwnDevicetree);
}

// Boots the boot options, default files and standard entries on Volumes.
// Returns EFI_SUCCESS once one has run, or EFI_NOT_FOUND if there is
// nothing.
STATIC EFI_STATUS
StandardBoot (
  IN CONST MENU_HOST         *Host,
  IN CONST EFI_HANDLE        *Volumes,
  IN UINTN                    Count,
  IN CONST MENU_BOOT_CONTEXT *Ctx
)
{
  STATIC CHAR8 Info[96];
  BOOT_SCOPE   Scope    = {.Only         = TRUE,
                           .Volumes      = Volumes,
                           .VolumeCount  = Count,
                           .DefaultFiles = TRUE};
  BOOT_HOST    BootHost = {
    .Context         = (VOID *)Ctx,
    .ModelDevicetree = StdModelDevicetree,
    .BeforeStart     = StdBeforeStart,
    .AfterReturn     = ReturnedToMenu,
  };
  BOOTER     Booter;
  SETTINGS   Settings;
  CHAR8     *Why = NULL;
  EFI_STATUS Status;

  MenuLog ("standard boot on %llu drive(s)", (UINT64)Count);
  // LoaderInfo names the ABL, since that is the loader the OS knows.
  AsciiStrCopy (Info, sizeof (Info), "OpenABL ");
  AsciiStrAppend (Info, sizeof (Info), Ctx->Version);
  BooterNew (&Booter, Info, ClockNowUs (), &Scope);
  if (!Booter.Plan.Count) {
    MenuLog ("no standard boot entries");
    BooterFree (&Booter);
    return EFI_NOT_FOUND;
  }
  for (UINTN Index = 0; Index < Booter.Plan.Count; Index++) {
    CHAR8 *Description = BooterDescribe (&Booter, &Booter.Plan.Items[Index]);
    MenuLog ("plan %llu: %s", (UINT64)Index, Description ? Description : "");
    FreePool (Description);
  }
  SettingsLoad (&Settings);
  if (Settings.BootLog) {
    // The boot's steps on screen too, to see where one stops.
    SerialToScreen ();
  }
  switch (BooterBoot (&Booter, &BootHost, FALSE, 0, &Why)) {
  case BOOT_FAILURE_OK:
    MenuLog ("the booted image returned");
    Status = EFI_SUCCESS;
    break;
  case BOOT_FAILURE_NOTHING_FOUND:
    Status = EFI_NOT_FOUND;
    break;
  default:
    MenuLog ("standard boot failed: %s", Why ? Why : "");
    Status = EFI_LOAD_ERROR;
  }
  FreePool (Why);
  BooterFree (&Booter);
  return Status;
}

// Starts what Boot entries picked (an entry or a drive's default file) and
// clears the pick. Returns TRUE if it started.
STATIC BOOLEAN
BootPick (
  IN CONST MENU_HOST         *Host,
  IN CONST MENU_BOOT_CONTEXT *Ctx,
  IN CONST EFI_HANDLE        *Volumes,
  IN UINTN                    Count
)
{
  OABL_BUFFER Pick    = {0};
  OABL_BUFFER Path    = {0};
  EFI_HANDLE  Drive   = NULL;
  CHAR8       Id[256] = {0};
  UINT16      Len;

  if (!SettingsFlagGet (SETTINGS_FLAG_BOOT_ENTRY_ONCE, &Pick)) {
    return FALSE;
  }
  SettingsFlagSet (SETTINGS_FLAG_BOOT_ENTRY_ONCE, NULL, 0);
  // A damaged pick matches nothing.
  if (GetLe16 (Pick.Data, Pick.Len, 0, &Len) && Pick.Len > 2u + Len &&
      Pick.Len - 2 - Len < sizeof (Id)) {
    CopyMem (Id, Pick.Data + 2 + Len, Pick.Len - 2 - Len);
    for (UINTN Index = 0; Index < Count && !Drive; Index++) {
      if (PathsHandlePath (Volumes[Index], &Path) && Path.Len == Len &&
          CompareMem (Path.Data, Pick.Data + 2, Len) == 0) {
        Drive = Volumes[Index];
      }
      BufferFree (&Path);
    }
  }
  BufferFree (&Pick);
  MenuLog ("Boot entries pick: %s", Id);
  if (!Drive) {
    return FALSE;
  }
  if (AsciiStrEq (Id, MENU_PICK_DEFAULT_FILE)) {
    DEFAULT_FILES_HOST   Files   = FilesHost (Ctx);
    BOOT_ENTRIES_VOLUMES Scanned = {0};
    BOOLEAN              Ran     = FALSE;

    // The file as the shared scan found it.
    BootEntriesScan (&Drive, 1, &Scanned);
    if (Scanned.Count) {
      Ran = DefaultFilesBoot (
              Drive, &Scanned.Items[0].DefaultFile, &Files, NULL
            ) == DEFAULT_FILES_OUTCOME_RETURNED;
    }
    VecFree (&Scanned);
    return Ran;
  }
  BliSet ("LoaderEntryOneShot", Id);
  return StandardBoot (Host, &Drive, 1, Ctx) == EFI_SUCCESS;
}

// Runs the Linux boot on the drives the boot source allows. Returns
// EFI_SUCCESS if an image ran and returned.
STATIC EFI_STATUS
BootDrives (IN CONST MENU_HOST *Host)
{
  MENU_BOOT_CONTEXT Ctx;
  EFI_HANDLE       *Volumes;
  UINTN             Count;
  EFI_STATUS        Status;

  if (!BootContextOf (Host, &Ctx)) {
    return EFI_NOT_READY;
  }
  // USB host is up by now, in case the file is on a USB drive.
  VariablesFromOs (&Ctx);
  MenuBootVolumes (&Ctx, &Volumes, &Count);
  if (!Count) {
    FreePool (Volumes);
    MenuLog ("no drive the boot source allows");
    return EFI_NOT_FOUND;
  }
  if (BootPick (Host, &Ctx, Volumes, Count)) {
    FreePool (Volumes);
    return EFI_SUCCESS;
  }
  Status = StandardBoot (Host, Volumes, Count, &Ctx);
  FreePool (Volumes);
  return Status;
}

// USB host

// Returns TRUE if we are a boot-service driver. Unlike an application, it
// stays loaded after returning EFI_SUCCESS, so callbacks can remain.
STATIC BOOLEAN
Resident (VOID)
{
  EFI_LOADED_IMAGE_PROTOCOL *LoadedImage =
    GetProtocol (gImageHandle, &gEfiLoadedImageProtocolGuid);

  return LoadedImage && LoadedImage->ImageCodeType == EfiBootServicesCode;
}

// Brings USB host up and installs its protocol. EFI_SUCCESS means something
// stays on, so we must stay loaded.
STATIC EFI_STATUS
UsbHostUpQuirked (VOID)
{
  QCOM_CHIP        Chip;
  USB_HOST_BOARD   Board;
  USB_HOST_OUTCOME Outcome;
  EFI_STATUS       Status;
  UINT32           Id;

  if (!Resident ()) {
    MenuLog ("built as an application, so it can't stay loaded: no USB host");
    return EFI_UNSUPPORTED;
  }
  if (!QcomChip (&Chip)) {
    MenuLog ("no ChipInfo: no USB host");
    return EFI_UNSUPPORTED;
  }
  Id = EFI_ERROR (Chip.Id.Status) ? 0 : Chip.Id.Value;
  if (!SocUsbHost (Id, &Board)) {
    MenuLog ("no USB host on chip %u (%s)", Id, Chip.Name);
    return EFI_UNSUPPORTED;
  }
  Outcome = UsbHostBringUp (Board, gMenuEfiLog);
  if (!Outcome.Resident) {
    return EFI_NOT_FOUND;
  }
  Status = UsbHostInstallProtocol ();
  if (EFI_ERROR (Status)) {
    MenuLog ("offering the USB host protocol failed: %s", MENU_STATUS (Status));
  }
  return EFI_SUCCESS;
}

// Brings USB host up for booting from a USB drive. On error nothing is left
// on.
STATIC EFI_STATUS
UsbHostUp (VOID)
{
  UINT32     Chip = QuirksChipId ();
  EFI_STATUS Status;

  // The GPT quirk must be in place before the drive's partitions are read.
  // The FAT quirk applies to what gets mounted.
  QuirksGptClobber (Chip, gMenuEfiLog);
  Status = UsbHostUpQuirked ();
  QuirksFatCache (Chip, gMenuEfiLog);
  return Status;
}

// Brings USB host up for a USB boot or the model list, unless it is up
// already. Returns TRUE if a drive is up.
STATIC BOOLEAN
UsbHostOn (VOID)
{
  EFI_STATUS Status;
  BOOLEAN    Up;

  if (UsbHostIsUp ()) {
    return TRUE;
  }
  Status = UsbHostUp ();
  Up     = UsbHostIsUp ();
  MenuLog (
    "USB host: %s%s", MENU_STATUS (Status),
    Up ? ", a USB drive is up" : ", no USB drive"
  );
  return Up;
}

EFI_STATUS
MenuLiveUsbHostUp (IN CONST MENU_HOST *Host)
{
  EFI_STATUS Status;

  if (gUsbLive) {
    return EFI_SUCCESS;
  }
  Status = MenuHostAction (Host, OPENABL_MENU_ACTION_GADGET_PAUSE);
  if (Status != EFI_SUCCESS) {
    return Status;
  }
  if (UsbHostOn ()) {
    gUsbLive = TRUE;
    return EFI_SUCCESS;
  }
  UsbHostTeardown ();
  Status = MenuHostAction (Host, OPENABL_MENU_ACTION_GADGET_RESUME);
  MenuLog ("fastboot back: %s", MENU_STATUS (Status));
  return EFI_NOT_FOUND;
}

EFI_STATUS
MenuLiveUsbHostDown (IN CONST MENU_HOST *Host)
{
  if (!gUsbLive) {
    return EFI_SUCCESS;
  }
  gUsbLive = FALSE;
  UsbHostTeardown ();
  return MenuHostAction (Host, OPENABL_MENU_ACTION_GADGET_RESUME);
}

// FLAG_MAIN: the whole boot

// In verbose mode the log on screen says why nothing booted, so keep it up
// until a key is pressed.
STATIC VOID
HoldLogUntilKey (IN CONST MENU_HOST_STATE *State)
{
  INPUT_KEYS Keys = InputKeysNew ();

  if (State->Settings.AblMode == ABL_MODE_SILENT) {
    return;
  }
  MenuLog ("Press any key to go to the menu");
  for (;;) {
    INPUT_EVENTS Events = {0};
    UINTN        Count;

    InputKeysPoll (&Keys, ClockNowMs (), &Events);
    Count = Events.Count;
    VecFree (&Events);
    if (Count) {
      return;
    }
    gBS->Stall (10000);
  }
}

// Boots Linux: boot options, then each disk's default files and standard
// entries. Returns only if nothing booted, with a MENU_START_RESULT_*
// reason. *UsbUp says whether USB host came up.
STATIC UINT8
LinuxBoot (
  IN CONST MENU_HOST *Host,
  IN BOOLEAN          Usb,
  OUT BOOLEAN        *UsbUp
)
{
  UINT8 Result;

  DisplayHandoverArm (MenuHostLogFn);
  MenuHostAction (Host, OPENABL_MENU_ACTION_BOOT_PREP);
  *UsbUp = Usb && UsbHostOn ();
  Result = BootDrives (Host) == EFI_SUCCESS ? MENU_START_RESULT_RETURNED
                                            : MENU_START_RESULT_NOTHING;
  if (Usb) {
    UsbHostTeardown ();
  }
  return Result;
}

// Starts Linux from the menu without a restart, leaving fastboot running.
// Returns only if nothing booted, with the reason.
STATIC UINT8
StartHere (IN CONST MENU_HOST *Host)
{
  MENU_HOST_STATE State;
  UINT8           Result;
  BOOLEAN         Usb;
  BOOLEAN         UsbUp = FALSE;

  if (EFI_ERROR (MenuHostState (Host, &State))) {
    return MENU_START_RESULT_NOTHING;
  }
  Usb = State.Settings.BootSource == BOOT_SOURCE_USB;
  MenuLog (
    "starting Linux in this boot%s", Usb ? ", fastboot paused for USB host" : ""
  );
  if (Usb &&
      MenuHostAction (Host, OPENABL_MENU_ACTION_GADGET_PAUSE) != EFI_SUCCESS) {
    Result = MENU_START_RESULT_NO_USB;
  } else {
    Result = LinuxBoot (Host, Usb, &UsbUp);
    if (Usb) {
      MenuHostAction (Host, OPENABL_MENU_ACTION_GADGET_RESUME);
    }
    if (Usb && !UsbUp) {
      Result = MENU_START_RESULT_NO_USB;
    }
  }
  MenuLog ("nothing booted (%u)", Result);
  HoldLogUntilKey (&State);
  return Result;
}

// Starts fastboot and runs the menu, which serves fastboot from its poll,
// until fastboot ends. Qualcomm's menu is shown if ours can't run. If Start
// Linux boots nothing, the menu comes back and says why.
STATIC EFI_STATUS
FastbootPath (
  IN CONST MENU_HOST *Host,
  IN UINT8            CameBack
)
{
  EFI_STATUS Status = MenuHostAction (Host, OPENABL_MENU_ACTION_FASTBOOT_START);

  if (Status != EFI_SUCCESS) {
    MenuLog ("fastboot didn't start (%s)", MENU_STATUS (Status));
    return Status;
  }
  gFastbootUp = TRUE;
  for (;;) {
    MENU_END End;

    // Keep the ABL's log off the menu. The Log screen shows it.
    AblConsoleHold (TRUE);
    End = MenuRun (Host, FALSE, CameBack);
    AblConsoleHold (FALSE);
    // If the menu left USB host up, bring fastboot's gadget back.
    MenuLiveUsbHostDown (Host);
    if (End.Kind == MENU_END_LEFT) {
      break;
    }
    if (End.Kind == MENU_END_FAILED) {
      MenuLog (
        "the menu couldn't run (%s): Qualcomm's fastboot menu",
        MENU_STATUS (End.Status)
      );
      MenuHostAction (Host, OPENABL_MENU_ACTION_FASTBOOT_MENU);
      break;
    }
    CameBack = StartHere (Host);
  }
  gFastbootUp = FALSE;
  return MenuHostAction (Host, OPENABL_MENU_ACTION_FASTBOOT_STOP);
}

// Consumes the menu's ShowModelMenu request, made because fastboot holds
// the USB controller the scan needs. It counts only with a USB boot source
// on an ABL with USB host.
STATIC BOOLEAN
ModelListRequested (IN CONST MENU_HOST_STATE *State)
{
  if (!(State->Flags & OPENABL_MENU_STATE_USB_HOST)) {
    return FALSE;
  }
  if (!SettingsFlagIs (SETTINGS_FLAG_SHOW_MODEL_MENU, 1)) {
    return FALSE;
  }
  SettingsFlagSet (SETTINGS_FLAG_SHOW_MODEL_MENU, NULL, 0);
  if (State->Settings.BootSource != BOOT_SOURCE_USB) {
    MenuLog ("model list asked for, but the boot source isn't USB: ignored");
    return FALSE;
  }
  return TRUE;
}

// Prepares storage, brings USB host up and runs the menu on its model list.
// Restarts to the bootloader afterwards, even if the menu couldn't run.
STATIC EFI_STATUS
ModelListAfterRestart (IN CONST MENU_HOST *Host)
{
  MENU_END End;

  MenuLog ("the model list, after the restart for it");
  QuirksPrepareStorage (QuirksChipId (), gMenuEfiLog);
  UsbHostOn ();
  AblConsoleHold (TRUE);
  End = MenuRun (Host, TRUE, MENU_START_RESULT_NONE);
  AblConsoleHold (FALSE);
  if (End.Kind == MENU_END_FAILED) {
    MenuLog ("the menu couldn't run (%s)", MENU_STATUS (End.Status));
  }
  return MenuHostAction (Host, OPENABL_MENU_ACTION_RESTART_BOOTLOADER);
}

// Returns TRUE if Start would boot a drive's default file first. Plans the
// boot on Volumes without consuming BootNext or LoaderEntryOneShot.
STATIC BOOLEAN
DefaultFileFirst (
  IN CONST EFI_HANDLE *Volumes,
  IN UINTN             Count
)
{
  BOOT_SCOPE Scope = {.Only         = TRUE,
                      .Volumes      = Volumes,
                      .VolumeCount  = Count,
                      .DefaultFiles = TRUE,
                      .Peek         = TRUE};
  BOOTER     Booter;
  BOOLEAN    First;

  BooterNew (&Booter, "", 0, &Scope);
  First = Booter.Plan.Count && Booter.Plan.Items[0].DefaultFile;
  BooterFree (&Booter);
  return First;
}

// Reads what the menu timeout asks for, as systemd-boot does: loader.conf's
// timeout key (from the first allowed drive whose loader.conf has one),
// then LoaderConfigTimeout, then the one-shot LoaderConfigTimeoutOneShot,
// which always shows the entries. Storage must be ready. loader.conf comes
// from the shared scan, which Boot entries and the boot then reuse. When a
// default file boots first, none of them apply: it boots at once, and the
// one-shot variable is left for it (systemd-boot as BOOTAA64.EFI shows its
// own menu).
STATIC BLS_MENU
LoaderMenu (
  IN CONST MENU_BOOT_CONTEXT *Ctx,
  OUT UINT32                 *Seconds
)
{
  BOOT_ENTRIES_VOLUMES Scanned = {0};
  EFI_HANDLE          *Volumes;
  UINTN                Count;
  BLS_MENU             Menu = BLS_MENU_HIDDEN;
  CHAR8               *Value;

  *Seconds = 0;
  MenuBootVolumes (Ctx, &Volumes, &Count);
  if (DefaultFileFirst (Volumes, Count)) {
    MenuLog ("menu timeout: ignored, a default file boots first");
    FreePool (Volumes);
    return BLS_MENU_HIDDEN;
  }
  BootEntriesScan (Volumes, Count, &Scanned);
  for (UINTN Index = 0; Index < Scanned.Count; Index++) {
    if (Scanned.Items[Index].HasTimeout) {
      Menu     = Scanned.Items[Index].TimeoutMenu;
      *Seconds = Scanned.Items[Index].TimeoutSeconds;
      break;
    }
  }
  VecFree (&Scanned);
  FreePool (Volumes);
  Value = BliGet ("LoaderConfigTimeout");
  if (Value) {
    BlsParseTimeout (TextOf (Value), &Menu, Seconds);
    FreePool (Value);
  }
  Value = BliTake ("LoaderConfigTimeoutOneShot");
  if (Value) {
    if (BlsParseTimeout (TextOf (Value), &Menu, Seconds) &&
        Menu == BLS_MENU_HIDDEN) {
      Menu = BLS_MENU_FORCE;
    }
    FreePool (Value);
  }
  return Menu;
}

// Before a Linux boot, shows Boot entries if the menu timeout asks for it:
// a number of seconds counts down to the default, menu-force waits for a
// pick. 0, menu-hidden, menu-disabled or no timeout boots the default at
// once. Returns FALSE if Back asked for the menu instead of a boot.
STATIC BOOLEAN
EntriesBeforeBoot (
  IN CONST MENU_HOST *Host,
  IN BOOLEAN          Usb
)
{
  MENU_BOOT_CONTEXT Ctx;
  OABL_BUFFER       Pick = {0};
  CHAR8            *OneShot;
  BLS_MENU          Menu;
  UINT32            Seconds;
  MENU_END          End;

  if (!BootContextOf (Host, &Ctx)) {
    return TRUE;
  }
  QuirksPrepareStorage (QuirksChipId (), gMenuEfiLog);
  // LinuxBoot finds USB host up and keeps it.
  if (Usb) {
    UsbHostOn ();
  }
  // First, as the OS may have changed the variables read below.
  VariablesFromOs (&Ctx);
  // A pick from before a restart, or an entry the OS asked for, boots now.
  if (SettingsFlagGet (SETTINGS_FLAG_BOOT_ENTRY_ONCE, &Pick)) {
    BufferFree (&Pick);
    return TRUE;
  }
  OneShot = BliGet ("LoaderEntryOneShot");
  if (OneShot) {
    FreePool (OneShot);
    MenuLog ("menu timeout: skipped for LoaderEntryOneShot");
    return TRUE;
  }
  Menu = LoaderMenu (&Ctx, &Seconds);
  if (Menu == BLS_MENU_HIDDEN) {
    MenuLog ("menu timeout: none, booting the default");
    return TRUE;
  }
  if (Menu == BLS_MENU_FORCE) {
    MenuLog ("menu timeout: menu-force, Boot entries until a pick");
  } else {
    MenuLog ("menu timeout: %u s on Boot entries", Seconds);
  }
  AblConsoleHold (TRUE);
  End = MenuRunEntries (Host, Menu == BLS_MENU_FORCE ? 0 : Seconds);
  AblConsoleHold (FALSE);
  if (End.Kind == MENU_END_FAILED) {
    MenuLog (
      "Boot entries couldn't run (%s): booting the default",
      MENU_STATUS (End.Status)
    );
  }
  return End.Kind != MENU_END_OPEN_MENU;
}

// Uninstall CFW made Android the boot mode so recovery could wipe Android's
// data, and flagged it. On the first boot that isn't recovery's (the restart
// out of it) Linux becomes the boot mode again, and this boot follows it.
// Recovery boots, which may be the wipe or a restart during it, keep the
// flag. The setting is saved before the flag is cleared: if the clear
// fails, the next boot finds Linux already set and only clears it.
STATIC VOID
LinuxAfterRecovery (
  IN CONST MENU_HOST     *Host,
  IN OUT MENU_HOST_STATE *State,
  IN BOOLEAN              Charger
)
{
  BOOT_DECISION_START Start = MenuHostStateStart (State);
  SETTINGS            Want;
  SETTINGS            Stored;

  if (!SettingsFlagIs (SETTINGS_FLAG_LINUX_AFTER_RECOVERY, 1)) {
    return;
  }
  if (BootDecisionRecovery (
        &Start, State->Settings.BootMode == BOOT_MODE_ANDROID
      )) {
    MenuLog ("after uninstall: recovery, so Android stays the boot mode");
    return;
  }
  if (State->Settings.BootMode == BOOT_MODE_ANDROID) {
    // From misc, not State's settings, whose boot source may read as Auto
    // for a USB one this ABL can't use.
    SettingsLoad (&Want);
    Want.OffmodeCharging = State->Settings.OffmodeCharging;
    Want.BootMode        = BOOT_MODE_LINUX;
    if (SettingsSave (Host, &Want, &Stored) != SETTINGS_SAVED ||
        Stored.BootMode != BOOT_MODE_LINUX) {
      // The flag stays, so the next boot tries again.
      MenuLog ("after uninstall: Linux couldn't be made the boot mode");
      return;
    }
    MenuLog ("after uninstall: Linux is the boot mode again");
    State->Settings.BootMode = BOOT_MODE_LINUX;
    State->StartAndroid      = BootDecisionAndroid (&Start, FALSE, Charger);
  }
  SettingsFlagSet (SETTINGS_FLAG_LINUX_AFTER_RECOVERY, NULL, 0);
}

// Installs a staged ABL update and restarts. Returns if there wasn't one
// or it wasn't written.
STATIC VOID
UpdateScreen (
  IN FW_UPDATE_SCREEN Screen,
  IN CONST CHAR8     *Version,
  IN UINT32           Status,
  IN CONST CHAR8     *Why,
  IN VOID            *Context
)
{
  MENU_UPDATE_REASON Reason;

  switch (Status) {
  case FW_UPDATE_ERROR_RESOURCES:
    Reason = MENU_UPDATE_TOO_LARGE;
    break;
  case FW_UPDATE_ERROR_FORMAT:
    Reason = MENU_UPDATE_WRONG_DEVICE;
    break;
  case FW_UPDATE_ERROR_AUTH:
    Reason = MENU_UPDATE_DAMAGED;
    break;
  default:
    Reason = MENU_UPDATE_NOT_WRITTEN;
    break;
  }
  if (Screen == FW_UPDATE_SCREEN_INSTALLING) {
    Reason = MENU_UPDATE_INSTALLING;
  } else if (Screen == FW_UPDATE_SCREEN_DONE) {
    Reason = MENU_UPDATE_DONE;
  }
  MenuUpdateScreen ((CONST MENU_BOOT_CONTEXT *)Context, Reason, Version, Why);
}

STATIC VOID
FirmwareUpdate (IN CONST MENU_HOST *Host)
{
  MENU_BOOT_CONTEXT Ctx;
  EFI_HANDLE       *Volumes;
  UINTN             Count;
  FW_UPDATE_OUTCOME Outcome;

  if (!BootContextOf (Host, &Ctx)) {
    return;
  }
  QuirksPrepareStorage (QuirksChipId (), gMenuEfiLog);
  MenuBootVolumes (&Ctx, &Volumes, &Count);
  Outcome =
    FwUpdateRun (Host, Volumes, Count, UpdateScreen, &Ctx, gMenuEfiLog);
  FreePool (Volumes);
  if (Outcome == FW_UPDATE_WRITTEN) {
    MenuLog ("firmware updated; restarting into it");
    MenuHostAction (Host, OPENABL_MENU_ACTION_START);
  }
}

// Runs the boot described at MainBoot.
STATIC EFI_STATUS
RunBoot (
  IN CONST MENU_HOST     *Host,
  IN OUT MENU_HOST_STATE *State
)
{
  BOOT_DECISION_START Start = MenuHostStateStart (State);
  BOOLEAN             Charger;
  BOOLEAN             Alt;
  BOOLEAN             Usb;
  BOOLEAN             UsbUp;
  UINT8               Result;

  if (ModelListRequested (State)) {
    return ModelListAfterRestart (Host);
  }
  if (State->Entry & OPENABL_MENU_ENTRY_FASTBOOT) {
    MenuLog ("fastboot was asked for");
    return FastbootPath (Host, MENU_START_RESULT_NONE);
  }
  if (BootDecisionFastboot (&Start)) {
    MenuLog ("fastboot was asked for (Delete held)");
    return FastbootPath (Host, MENU_START_RESULT_NONE);
  }
  // Qualcomm's charger check, if the charger screen is enabled.
  Charger =
    State->Settings.OffmodeCharging &&
    MenuHostAction (Host, OPENABL_MENU_ACTION_CHARGER_BOOT) == EFI_SUCCESS;
  if (Charger) {
    gMenuHostChargerBoot = TRUE;
    MenuLog ("powered on by the charger");
  }
  LinuxAfterRecovery (Host, State, Charger);
  Alt = State->AltVolumeBoot;
  if ((State->StartAndroid || Charger) && !Alt) {
    BOOLEAN Recovery = BootDecisionRecovery (
      &Start, State->Settings.BootMode == BOOT_MODE_ANDROID
    );
    EFI_STATUS Status;

    // Android boots install updates too, from a drive the boot source
    // allows (the SD card). Not on the charger's boot, and not into
    // recovery, which should get the device going without writing ABL.
    if (!Charger && !Recovery) {
      FirmwareUpdate (Host);
    }

    MenuLog ("%s", Recovery ? "booting Android's recovery" : "booting Android");
    Status = MenuHostAction (
      Host, Recovery ? OPENABL_MENU_ACTION_BOOT_ANDROID_RECOVERY
                     : OPENABL_MENU_ACTION_BOOT_ANDROID
    );
    MenuLog ("Android didn't boot (%s)", MENU_STATUS (Status));
    // Report Android's failure, not a reason left over from an earlier
    // Linux boot.
    return FastbootPath (Host, MENU_START_RESULT_ANDROID_FAILED);
  }
  FirmwareUpdate (Host);
  Usb = (State->Flags & OPENABL_MENU_STATE_USB_HOST) &&
        (State->Settings.BootSource == BOOT_SOURCE_USB || Alt);
  if (!EntriesBeforeBoot (Host, Usb)) {
    MenuLog ("Boot entries: Back, so the menu");
    if (Usb) {
      // USB host may be up, so fastboot needs a restart.
      UsbHostTeardown ();
      MenuHostAction (Host, OPENABL_MENU_ACTION_RESTART_BOOTLOADER);
    }
    return FastbootPath (Host, MENU_START_RESULT_NONE);
  }
  Result = LinuxBoot (Host, Usb, &UsbUp);
  MenuLog ("nothing booted (%u); the menu says why", Result);
  HoldLogUntilKey (State);
  if (Usb) {
    // USB host was up, so fastboot needs a restart. Keep the reason across
    // it.
    if (EFI_ERROR (SettingsFlagSet (SETTINGS_FLAG_BOOT_FAILURE, &Result, 1))) {
      MenuLog ("the reason can't go across the restart");
    }
    MenuHostAction (Host, OPENABL_MENU_ACTION_RESTART_BOOTLOADER);
  }
  return FastbootPath (Host, Result);
}

// FLAG_MAIN: runs the whole boot. Fastboot if a key or the reboot reason
// asks for it, else Android or recovery if the boot mode says so (unless
// the alternate Volume Up boot applies), else Linux, falling back to
// fastboot. Returns EFI_UNSUPPORTED, having done nothing, if the ABL's
// state can't be read.
STATIC EFI_STATUS
MainBoot (IN CONST MENU_HOST *Host)
{
  MENU_HOST_STATE State;
  EFI_STATUS      Status;

  // Again, in case the early start couldn't read misc, before
  // MenuHostState reads the settings.
  SettingsSetUp (gMenuEfiLog);
  // A new store turns the charger screen on. The early start can't do it,
  // as devinfo isn't read until the ABL's DeviceInfoInit, which runs before
  // this.
  if (SettingsTakeNewStore ()) {
    Status = MenuHostAction (Host, OPENABL_MENU_ACTION_CHARGER_SCREEN_ON);
    MenuLog (
      "settings: charger screen on for the new store: %s",
      EFI_ERROR (Status) ? "failed" : "done"
    );
  }
  if (EFI_ERROR (MenuHostState (Host, &State))) {
    return EFI_UNSUPPORTED;
  }
  // RunBoot always acts, and EFI_UNSUPPORTED would make the ABL boot as if
  // we hadn't run.
  Status = RunBoot (Host, &State);
  return Status == EFI_UNSUPPORTED ? EFI_ABORTED : Status;
}

STATIC EFI_STATUS EFIAPI
RunHere (IN OPENABL_STORAGE_PROTOCOL *This);

// FLAG_EARLY: patches out SdccDxe's 1.8 V request, then stays loaded with
// the storage protocol the ABL connects its storage through. The GPT quirk
// can't run this early (it bootloops), only before a connect. It also makes
// XBL's Security protocols accept every image.
STATIC EFI_STATUS
Early (IN CONST MENU_HOST *Host)
{
  UINT32     Chip;
  UINT32     Patched;
  SETTINGS   Settings;
  EFI_STATUS Status;

  // Read the settings from misc, setting the store up the first time with
  // the device model an older loader stored.
  SettingsSetUp (gMenuEfiLog);
  SettingsLoad (&Settings);
  if (Settings.AblMode == ABL_MODE_VERBOSE) {
    AblConsoleShow ();
  }
  Chip    = QuirksChipId ();
  Patched = QuirksSdccUhs (Chip, Settings.SdDiagnostics, gMenuEfiLog);
  MenuLog ("early: %u SdccDxe site(s) patched", Patched);
  if (!Resident ()) {
    MenuLog (
      "built as an application, so it can't stay loaded: no storage protocol"
    );
    Status = EFI_UNSUPPORTED;
  } else {
    // From now on the ABL runs this copy through the storage protocol.
    QuirksSetRun (RunHere);
    Status = QuirksInstallProtocol (Chip);
    if (!EFI_ERROR (Status)) {
      // Accept the images we boot from drives. This waits until we stay
      // loaded, since the replacement checks are our own functions.
      SecurityAcceptAll (gMenuEfiLog);
      Status = EFI_SUCCESS;
    } else {
      MenuLog (
        "offering the storage protocol failed: %s", MENU_STATUS (Status)
      );
    }
  }
  // Run XBL's SD card detection once more as the ABL goes on.
  QuirksSignalSdDetect ();
  return Status;
}

// Entry

// Does what the host's flags ask. Again is TRUE when the ABL runs the copy
// left loaded at its start.
STATIC EFI_STATUS
Run (
  IN CONST MENU_HOST *Host,
  IN BOOLEAN          Again
)
{
  CHAR8 Hello[96];

  gMenuHost    = *Host;
  gMenuHostSet = TRUE;
  // Set up the ABL's libfdt and inflate before anything edits a devicetree.
  AblLibInit ();
  SPrint (
    Hello, sizeof (Hello), "openabl-menu %s%s", MENU_VERSION,
    Again ? " running again (the copy loaded at the start)" : " starting"
  );
  if (MenuHostFlags (Host) & OPENABL_MENU_FLAG_EARLY) {
    EFI_STATUS Status;
    // The ABL's log is ours. Keep it from here.
    AblConsoleDirect (TRUE);
    MenuHostLog (Host, Hello);
    Status = Early (Host);
    AblConsoleDirect (FALSE);
    return Status;
  }
  MenuHostLog (Host, Hello);
  if (!(MenuHostFlags (Host) & OPENABL_MENU_FLAG_MAIN)) {
    return EFI_UNSUPPORTED;
  }
  return MainBoot (Host);
}

// The storage protocol's Run. The ABL calls it to run the copy left loaded
// at the early start instead of loading another.
STATIC EFI_STATUS EFIAPI
RunHere (IN OPENABL_STORAGE_PROTOCOL *This)
{
  MENU_HOST Host;

  (VOID)This;
  gBS->SetWatchdogTimer (0, 0x10000, 0, NULL);
  if (!MenuHostLocate (&Host)) {
    return EFI_NOT_FOUND;
  }
  return Run (&Host, TRUE);
}

EFI_STATUS EFIAPI
efi_main (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE *SystemTable
)
{
  MENU_HOST Host;

  UefiInit (ImageHandle, SystemTable);
  gBS->SetWatchdogTimer (0, 0x10000, 0, NULL);
  // Started by something other than the ABL.
  if (!MenuHostLocate (&Host)) {
    return EFI_NOT_FOUND;
  }
  return Run (&Host, FALSE);
}

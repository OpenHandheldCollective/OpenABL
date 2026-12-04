/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026-present Open Handheld Collective
 *   https://github.com/OpenHandheldCollective
 */

/**
  Menu - the menu, the settings it stores, and its commands.
*/

#include "Menu/Menu.h"

#include "Base/Memory.h"
#include "Base/Buffer.h"
#include "Base/Print.h"
#include "Base/Text.h"
#include "Core/SysInfoText.h"
#include "Core/UsbHostRegs.h"
#include "Efi/Abl.h"
#include "Efi/Efi.h"
#include "Efi/DefaultFiles.h"
#include "Efi/Display.h"
#include "Efi/Input.h"
#include "Efi/Models.h"
#include "Efi/NestedDisk.h"
#include "Efi/Qcom.h"
#include "Efi/Quirks.h"
#include "Efi/SysInfo.h"
#include "Efi/Uninstall.h"
#include "Efi/UsbHost.h"
#include "Efi/UsbStorage.h"
#include "Efi/Files.h"
#include "Ui/Lang.h"
#include "Ui/Ui.h"
#include "View/View.h"
#ifdef OABL_STANDARD_BOOT
#include "Boot/BootEntries.h"
#endif

extern CONST UINT8 gOablAssetFont[];
extern CONST UINTN gOablAssetFontSize;

// Reads and deletes BootFailure, why the boot before a restart into
// fastboot found nothing. Never returns NO_USB, which would make the menu
// restart for it again.
STATIC UINT8
CarriedResult (VOID)
{
  OABL_BUFFER Stored = {0};
  UINT8       Result;

  if (!SettingsFlagGet (SETTINGS_FLAG_BOOT_FAILURE, &Stored) ||
      Stored.Len != 1) {
    BufferFree (&Stored);
    return MENU_START_RESULT_NONE;
  }
  Result = Stored.Data[0];
  BufferFree (&Stored);
  SettingsFlagSet (SETTINGS_FLAG_BOOT_FAILURE, NULL, 0);
  MenuLog ("the boot before the restart: %u", Result);
  return Result >= MENU_START_RESULT_NOTHING &&
             Result <= MENU_START_RESULT_RETURNED
           ? Result
           : MENU_START_RESULT_NONE;
}

SETTINGS_CAPS
MenuCapsOf (IN CONST MENU_HOST_STATE *State)
{
  return (SETTINGS_CAPS){
    .Android       = TRUE,
    .UsbHost       = (State->Flags & OPENABL_MENU_STATE_USB_HOST) != 0,
    .CfwOnInternal = UninstallCfwOnInternal (QuirksChipId (), gMenuEfiLog),
    .AlternateSlot = (State->Flags & OPENABL_MENU_STATE_ALTERNATE_SLOT) != 0,
    .DeviceInfo    = TRUE,
    .Log           = TRUE,
  };
}

// Copies Text into Out, or "" when Text is NULL, and frees Text.
STATIC VOID
Take (
  OUT CHAR8 *Out,
  IN UINTN   OutSize,
  IN CHAR8  *Text OPTIONAL
)
{
  AsciiStrCopy (Out, OutSize, Text ? Text : "");
  FreePool (Text);
}

// Fills the info card. A value that isn't known is left empty, and the view
// draws it in the current language.
STATIC VOID
InfoOf (OUT DEVICE_INFO *Info)
{
  *Info = (DEVICE_INFO){0};
  Take (
    Info->Firmware, sizeof (Info->Firmware), Utf16ToStr (gST->FirmwareVendor)
  );
  Take (Info->Soc, sizeof (Info->Soc), SysInfoSoc ());
  Take (Info->Ram, sizeof (Info->Ram), SysInfoRam ());
  Take (Info->Storage, sizeof (Info->Storage), SysInfoStorage ());
  Take (Info->SdCard, sizeof (Info->SdCard), SysInfoSdCard ());
}

// The menu

typedef struct _MENU_STATE {
  MENU_HOST Host;
  // The settings as stored, plus the display preferences.
  SETTINGS      Stored;
  SETTINGS_CAPS Caps;
  // Started on the model list after the restart for it. USB host is up, so
  // the USB boot source can be scanned.
  BOOLEAN StartModels;
  // When to restart into recovery after an uninstall, in ms. 0 for never.
  UINT64 RestartAt;
  // When to next ask fastboot whether it wrote a partition, in ms.
  UINT64 RefreshAt;
  // Why the last Start Linux didn't boot (MENU_START_RESULT_*).
  UINT8 CameBack;
  // Boot entries before a boot: a pick boots in this boot, with no
  // restart. OpenMenu is set when Back asked for the menu instead.
  BOOLEAN BootPicker;
  BOOLEAN OpenMenu;
  // For the device info screen.
  CHAR8 AblVersion[64];
  UINTN DisplayW, DisplayH;
} MENU_STATE;

// How long the uninstall's result stays on screen before recovery starts.
#define UNINSTALL_RESTART_MS 5000

// Sets up a menu run and fills the info card in Info.
STATIC EFI_STATUS
MenuNew (
  OUT MENU_STATE     *M,
  IN CONST MENU_HOST *Host,
  IN BOOLEAN          StartModels,
  IN UINT8            CameBack,
  OUT DEVICE_INFO    *Info
)
{
  MENU_HOST_STATE State;
  EFI_STATUS      Status = MenuHostState (Host, &State);
  UINT8           Carried;
  CHAR8          *Version;

  if (EFI_ERROR (Status)) {
    return Status;
  }
  *M          = (MENU_STATE){.Host = *Host, .StartModels = StartModels};
  M->Caps     = MenuCapsOf (&State);
  M->Stored   = State.Settings;
  LangSet (M->Stored.Language);
  Version = MenuHostText (State.Version, sizeof (State.Version));
  AsciiStrCopy (M->AblVersion, sizeof (M->AblVersion), Version ? Version : "");
  FreePool (Version);
  Carried     = CarriedResult ();
  M->CameBack = CameBack == MENU_START_RESULT_NONE ? Carried : CameBack;
  InfoOf (Info);
  return EFI_SUCCESS;
}

// Saves Want, and keeps what is stored afterwards. Caps stay: a save
// doesn't change them, and the uninstall updates CfwOnInternal itself.
// Returns an error message, or NULL.
STATIC CONST CHAR8 *
Save (
  IN OUT MENU_STATE *M,
  IN CONST SETTINGS *Want
)
{
  switch (SettingsSave (&M->Host, Want, &M->Stored)) {
  case SETTINGS_SAVED:
    return NULL;
  case SETTINGS_MODEL_NOT_SAVED:
    return gStrings->AblModelFailed;
  case SETTINGS_NO_ABL:
    return gStrings->AblNotAnswering;
  default:
    return gStrings->AblSettingFailed;
  }
}

STATIC BOOLEAN
ChipBoard (OUT USB_HOST_BOARD *Board)
{
  QCOM_CHIP Chip;
  UINT32    Id;

  if (!QcomChip (&Chip)) {
    return FALSE;
  }
  Id = EFI_ERROR (Chip.Id.Status) ? 0 : Chip.Id.Value;
  return UsbHostBoardOf (Id, Chip.Name, Board);
}

// Returns TRUE if USB host can come up without a restart, with fastboot
// paused. This is an experiment, turned on by UsbHostLive.
STATIC BOOLEAN
UsbLive (IN CONST MENU_STATE *M)
{
  USB_HOST_BOARD Board;

  return M->Caps.UsbHost && M->Stored.UsbHostLive &&
         ChipBoard (&Board);
}

// Static, as the app state is large (log and device info lines).
STATIC APP        mApp;
STATIC INPUT_KEYS mKeys;

STATIC BOOLEAN
FlashInProgress (IN CONST MENU_STATE *M)
{
  return gFastbootUp &&
         MenuHostAction (&M->Host, OPENABL_MENU_ACTION_FLASH_STATUS) ==
           EFI_NOT_READY;
}

// Returns EFI_NOT_READY, and says so, for an action that restarts or powers
// off while fastboot downloads or writes. Every restart goes through here,
// so none of them can cut a flash short.
STATIC EFI_STATUS
Act (
  IN MENU_STATE *M,
  IN UINT32      Action
)
{
  EFI_STATUS Status;

  if (MenuHostActionResets (Action)) {
    if (FlashInProgress (M)) {
      MenuLog ("%s: not while flashing", MenuHostActionName (Action));
      AppOnFailed (&mApp, gStrings->FlashInProgress);
      return EFI_NOT_READY;
    }
    InputKeysClose (&mKeys);
  }
  MenuLog ("action %s", MenuHostActionName (Action));
  Status = MenuHostAction (&M->Host, Action);
  MenuLog ("%s -> %s", MenuHostActionName (Action), MENU_STATUS (Status));
  return Status;
}

// Restarts for the model list. Fastboot holds the USB controller, so the
// ABL scans the USB boot source in the next boot, before starting fastboot.
// Returns only if the restart didn't happen.
STATIC EFI_STATUS
RestartToScan (IN MENU_STATE *M)
{
  STATIC CONST UINT8 One = 1;
  EFI_STATUS         Status;

  Status = SettingsFlagSet (SETTINGS_FLAG_SHOW_MODEL_MENU, &One, 1);
  if (EFI_ERROR (Status)) {
    return Status;
  }
  MenuLog ("set ShowModelMenu = 1");
  Status = Act (M, OPENABL_MENU_ACTION_START);
  if (Status == EFI_NOT_READY) {
    // Fastboot is busy: no restart, so no model menu after the next one.
    SettingsFlagSet (SETTINGS_FLAG_SHOW_MODEL_MENU, NULL, 0);
  }
  return Status;
}

// Brings USB host up or down for the menu, with fastboot's gadget paused
// while it is up.
STATIC EFI_STATUS
UsbHost (
  IN MENU_STATE *M,
  IN BOOLEAN     On
)
{
  EFI_STATUS Status =
    On ? MenuLiveUsbHostUp (&M->Host) : MenuLiveUsbHostDown (&M->Host);

  MenuLog ("USB host %s -> %s", On ? "up" : "down", MENU_STATUS (Status));
  return Status;
}

STATIC VOID
ScanDrives (
  IN MENU_STATE      *M,
  OUT SCANNED_MODELS *Found
)
{
  VOLUMES_HANDLE_LIST Drives = {0};

  QuirksPrepareStorage (QuirksChipId (), gMenuEfiLog);
  VolumesAllowed (M->Stored.BootSource, M->Caps.CfwOnInternal, FALSE, &Drives);
  ModelsScan (Drives.Items, Drives.Count, gMenuEfiLog, Found);
  MenuLog (
    "scan: %llu models on %llu drive(s)", (UINT64)Found->Count,
    (UINT64)Drives.Count
  );
  VecFree (&Drives);
}

// Finds the models on the allowed drives. For the USB boot source, UsbNow
// brings USB host up now if it can. Otherwise returns EFI_NOT_READY, and
// the ABL scans after a restart.
STATIC EFI_STATUS
FindModels (
  IN MENU_STATE      *M,
  IN BOOLEAN          UsbNow,
  OUT SCANNED_MODELS *Found
)
{
  *Found = (SCANNED_MODELS){0};
  if (M->Stored.BootSource == BOOT_SOURCE_USB && !M->StartModels) {
    if (!(UsbNow && UsbLive (M))) {
      return EFI_NOT_READY;
    }
    if (UsbHost (M, TRUE) != EFI_SUCCESS) {
      return EFI_NOT_READY;
    }
    ScanDrives (M, Found);
    // A failure only means fastboot didn't come back, and is logged.
    UsbHost (M, FALSE);
    return EFI_SUCCESS;
  }
  ScanDrives (M, Found);
  return EFI_SUCCESS;
}

STATIC CONST SCANNED_MODEL *
ModelNamed (
  IN CONST SCANNED_MODELS *Found,
  IN CONST CHAR8          *Name
)
{
  for (UINTN Index = 0; Index < Found->Count; Index++) {
    if (AsciiStrEq (Found->Items[Index].Name, Name)) {
      return &Found->Items[Index];
    }
  }
  return NULL;
}

STATIC UINT16
RotationOfModel (IN CONST SCANNED_MODEL *Model OPTIONAL)
{
  return Model && Model->HasRotation ? Model->Rotation : ROTATION_NONE;
}

// Configures the handheld UART gamepad from the selected model's devicetree,
// or from the drive's devicetrees when all scanned models share the same
// gamepad configuration.
STATIC VOID
ApplyModelsGamepad (
  IN CONST SCANNED_MODELS *Found,
  IN CONST CHAR8          *ModelName
)
{
  if (ModelName[0]) {
    CONST SCANNED_MODEL *Model = ModelNamed (Found, ModelName);

    InputKeysConfigureGamepad (
      &mKeys, Model && Model->HasGamepad ? &Model->Gamepad : NULL
    );
    return;
  }
  if (!Found->Count || !Found->Items[0].HasGamepad) {
    InputKeysConfigureGamepad (&mKeys, NULL);
    return;
  }
  for (UINTN Index = 1; Index < Found->Count; Index++) {
    if (!Found->Items[Index].HasGamepad ||
        CompareMem (
          &Found->Items[Index].Gamepad, &Found->Items[0].Gamepad,
          sizeof (DT_GAMEPAD)
        ) != 0) {
      InputKeysConfigureGamepad (&mKeys, NULL);
      return;
    }
  }
  InputKeysConfigureGamepad (&mKeys, &Found->Items[0].Gamepad);
}

// Scans the allowed drives to configure the handheld gamepad from the active
// devicetree and looks up the selected model's panel rotation the first time
// the menu runs with it, so Auto is right from the first screen.
STATIC VOID
LearnModelRotation (IN OUT MENU_STATE *M)
{
  SCANNED_MODELS       Found;
  CONST SCANNED_MODEL *Model;
  SETTINGS             Want;
  EFI_STATUS           Status;
  CHAR8                Text[8];

  Status = FindModels (M, FALSE, &Found);
  if (EFI_ERROR (Status)) {
    MenuLog (
      "couldn't look up the model's devicetree: %s", MENU_STATUS (Status)
    );
    InputKeysConfigureGamepad (&mKeys, NULL);
    return;
  }
  ApplyModelsGamepad (&Found, M->Stored.Model);
  if (!M->Stored.Model[0] || M->Stored.ModelRotationKnown) {
    ModelsFree (&Found);
    return;
  }
  // Not found, say with the card out: try again at the next start.
  Model = ModelNamed (&Found, M->Stored.Model);
  if (!Model) {
    MenuLog ("panel rotation of %s: the model wasn't found", M->Stored.Model);
    ModelsFree (&Found);
    return;
  }
  Want                    = M->Stored;
  Want.ModelRotation      = RotationOfModel (Model);
  Want.ModelRotationKnown = TRUE;
  if (Want.ModelRotation == ROTATION_NONE) {
    AsciiStrCopy (Text, sizeof (Text), "none");
  } else {
    AsciiStrFromU64 (Text, sizeof (Text), Want.ModelRotation);
  }
  Save (M, &Want);
  MenuLog ("panel rotation of %s: %s", M->Stored.Model, Text);
  ModelsFree (&Found);
}

// The devicetree's rotation is for the panel as Linux drives it, so stop
// XBL turning it. Only asked once, as it can't be undone.
STATIC VOID
ClearPanelTurnForModel (IN OUT APP *A)
{
  STATIC BOOLEAN Asked;

  if (Asked || A->Settings.ModelRotation == ROTATION_NONE) {
    return;
  }
  Asked = TRUE;
  if (QcomClearPanelTurn ()) {
    AppSetFirmwareRotation (A, 0);
    MenuLog ("XBL's panel turn is off, so the devicetree's rotation holds");
  } else {
    MenuLog ("XBL can't stop turning the panel; adding its turn instead");
  }
}

// Builds the model list for the UI, and saves the selected model's rotation
// for the next start. Caller frees *Out.
STATIC EFI_STATUS
Scan (
  IN OUT MENU_STATE *M,
  OUT MODEL        **Out,
  OUT UINTN         *Count
)
{
  SCANNED_MODELS       Found;
  EFI_STATUS           Status = FindModels (M, TRUE, &Found);
  CONST SCANNED_MODEL *Selected;

  if (EFI_ERROR (Status)) {
    return Status;
  }
  ApplyModelsGamepad (&Found, M->Stored.Model);
  Selected = M->Stored.Model[0] ? ModelNamed (&Found, M->Stored.Model) : NULL;
  if (Selected && (!M->Stored.ModelRotationKnown ||
                   M->Stored.ModelRotation != RotationOfModel (Selected))) {
    SETTINGS Want           = M->Stored;
    Want.ModelRotation      = RotationOfModel (Selected);
    Want.ModelRotationKnown = TRUE;
    Save (M, &Want);
  }
  *Count = Found.Count;
  *Out   = AllocateZeroArray (Found.Count ? Found.Count : 1, sizeof (**Out));
  for (UINTN Index = 0; *Out && Index < Found.Count; Index++) {
    AsciiStrCopy (
      (*Out)[Index].Name, sizeof (*Out)[Index].Name, Found.Items[Index].Name
    );
    (*Out)[Index].Rotation = RotationOfModel (&Found.Items[Index]);
    AsciiStrCopy (
      (*Out)[Index].Source, sizeof (*Out)[Index].Source, gStrings->SrcAblScan
    );
  }
  if (!*Out) {
    *Count = 0;
  }
  ModelsFree (&Found);
  return EFI_SUCCESS;
}

#ifdef OABL_STANDARD_BOOT
// The drives Boot entries lists, and each row's drive and id.
STATIC BOOT_ENTRIES_VOLUMES mVolumes;
STATIC UINTN                mEntryVolume[MAX_ENTRIES];
STATIC CHAR8                mEntryIds[MAX_ENTRIES][256];

STATIC ENTRY_KIND
EntryKind (IN BOOT_ENTRY_SOURCE Source)
{
  switch (Source) {
  case BOOT_ENTRY_SOURCE_TYPE1:
    return ENTRY_KIND_BLS;
  case BOOT_ENTRY_SOURCE_UKI:
    return ENTRY_KIND_UKI;
  case BOOT_ENTRY_SOURCE_EXTLINUX:
    break;
  }
  return ENTRY_KIND_EXTLINUX;
}

// Adds a row for drive Volume of mVolumes, if there is room.
STATIC VOID
AddRow (
  IN OUT ENTRY_VIEW *Views,
  IN OUT UINTN      *Count,
  IN UINTN           Volume,
  IN CONST CHAR8    *Title,
  IN ENTRY_KIND      Kind,
  IN CONST CHAR8    *Version OPTIONAL,
  IN BOOLEAN         Bad,
  IN CONST CHAR8    *Id
)
{
  CONST BOOT_ENTRIES_VOLUME *V = &mVolumes.Items[Volume];

  if (*Count < MAX_ENTRIES) {
    ENTRY_VIEW *View = &Views[*Count];

    AsciiStrCopy (View->Title, sizeof (View->Title), Title);
    AsciiStrCopy (
      View->Version, sizeof (View->Version), Version ? Version : ""
    );
    AsciiStrCopy (View->Drive, sizeof (View->Drive), V->Name ? V->Name : "");
    View->Kind           = Kind;
    View->Removable      = V->Removable;
    View->Bad            = Bad;
    mEntryVolume[*Count] = Volume;
    AsciiStrCopy (mEntryIds[(*Count)++], sizeof (mEntryIds[0]), Id);
  }
}

// Lists what Start would try on the allowed drives, in its order: each
// disk's entries as BootEntriesDiskOrder ranks them, so the default comes
// first even when the A/B entries are on separate partitions, then each
// drive's default file. Only in Linux boot mode. USB
// drives are skipped unless USB host is up, since fastboot owns the controller.
STATIC VOID
FillEntries (
  IN MENU_STATE *M,
  IN OUT APP    *A
)
{
  STATIC ENTRY_VIEW   Views[MAX_ENTRIES];
  VOLUMES_HANDLE_LIST Drives = {0};
  UINTN               Count  = 0;

  BootEntriesVolumesFree (&mVolumes);
  if (M->Stored.BootMode == BOOT_MODE_LINUX &&
      (M->Stored.BootSource != BOOT_SOURCE_USB || UsbHostIsUp ())) {
    QuirksPrepareStorage (QuirksChipId (), gMenuEfiLog);
    VolumesAllowed (
      M->Stored.BootSource, M->Caps.CfwOnInternal, FALSE, &Drives
    );
    BootEntriesDiscover (
      BytesOf (NULL, 0), TRUE, Drives.Items, Drives.Count, FALSE, &mVolumes
    );
  }
  for (UINTN Index = 0; Index < mVolumes.Count; Index++) {
    BOOT_ENTRIES_REFS Refs = {0};

    if (!BootEntriesDiskStart (mVolumes.Items, Index)) {
      continue;
    }
    BootEntriesDiskOrder (mVolumes.Items, mVolumes.Count, Index, &Refs);
    for (UINTN Index2 = 0; Index2 < Refs.Count; Index2++) {
      UINTN             Volume = Refs.Items[Index2].Volume;
      CONST BOOT_ENTRY *Entry =
        &mVolumes.Items[Volume].Entries.Items[Refs.Items[Index2].Entry];

      AddRow (
        Views, &Count, Volume, Entry->Title ? Entry->Title : Entry->Id,
        EntryKind (Entry->Source), Entry->Version,
        BootEntryIsBad (Entry), Entry->Id
      );
    }
    VecFree (&Refs);
  }
  // Then the default files, which Start tries on each drive in turn.
  for (UINTN Index = 0; Index < mVolumes.Count; Index++) {
    for (UINTN Index2 = 0;
         Index2 < sizeof (gDefaultFilesPaths) / sizeof (*gDefaultFilesPaths);
         Index2++) {
      if (FilesExists (mVolumes.Items[Index].Fs, gDefaultFilesPaths[Index2])) {
        // The partition's name, such as ROCKNIX, else the file name, such
        // as BOOTAA64.EFI.
        CONST CHAR8 *Title = mVolumes.Items[Index].PartName;

        if (!Title) {
          Title = gDefaultFilesPaths[Index2] + sizeof ("\\EFI\\BOOT\\") - 1;
        }
        AddRow (
          Views, &Count, Index, Title, ENTRY_KIND_DEFAULT_FILE, NULL, FALSE,
          MENU_PICK_DEFAULT_FILE
        );
        break;
      }
    }
  }
  MenuLog ("Boot entries: %llu", (UINT64)Count);
  AppSetEntries (A, Views, Count);
  VecFree (&Drives);
}

// Stores row Index of Boot entries as the next Start's pick.
STATIC VOID
PickEntry (IN UINTN Index)
{
  CONST OABL_BUFFER *Dev  = &mVolumes.Items[mEntryVolume[Index]].Dev;
  OABL_BUFFER        Pick = {0};
  EFI_STATUS         Status;

  BufferAppendLe16 (&Pick, (UINT16)Dev->Len);
  BufferAppend (&Pick, Dev->Data, Dev->Len);
  BufferAppend (&Pick, mEntryIds[Index], AsciiStrLen (mEntryIds[Index]));
  Status = SettingsFlagSet (SETTINGS_FLAG_BOOT_ENTRY_ONCE, Pick.Data, Pick.Len);
  BufferFree (&Pick);
  MenuLog ("Boot entries: %s (%s)", mEntryIds[Index], MENU_STATUS (Status));
}
#endif

// Returns TRUE if Start Linux can boot without a restart. A USB drive also
// needs live USB host, since fastboot holds the controller.
STATIC BOOLEAN
StartsHere (IN CONST MENU_STATE *M)
{
  return M->Stored.BootMode == BOOT_MODE_LINUX &&
         (M->Stored.BootSource != BOOT_SOURCE_USB || UsbLive (M));
}

// Gets what the menu shows about the last Start Linux. Returns FALSE if
// there is nothing to show.
STATIC BOOLEAN
CameBackShown (
  IN CONST MENU_STATE *M,
  OUT BOOLEAN         *Ok,
  OUT BOOT_ERROR      *Error
)
{
  CONST CHAR8 *What;

  *Ok = FALSE;
  switch (M->CameBack) {
  case MENU_START_RESULT_NOTHING:
    What   = "nothing to boot";
    *Error = BOOT_ERROR_NO_IMAGE;
    break;
  case MENU_START_RESULT_RETURNED:
    What = "the booted image returned";
    *Ok  = TRUE;
    break;
  case MENU_START_RESULT_NO_USB:
    // Only shown if the restart for it didn't happen.
    What   = "USB host didn't come up";
    *Error = BOOT_ERROR_NO_IMAGE;
    break;
  case MENU_START_RESULT_ANDROID_FAILED:
    What   = "Android didn't start";
    *Error = BOOT_ERROR_ANDROID_FAILED;
    break;
  default:
    return FALSE;
  }
  MenuLog ("Start Linux came back: %s", What);
  return TRUE;
}

// Device info screen

typedef struct _LINE_LIST {
  TEXT_LINE *Items;
  UINTN      Count, Capacity;
} LINE_LIST;

// Adds a row, unless Value is NULL or empty, and frees Value.
STATIC VOID
Push (
  IN OUT LINE_LIST *Rows,
  IN CONST CHAR8   *Label,
  IN CHAR8         *Value OPTIONAL
)
{
  if (Value && Value[0] && Rows->Count < Rows->Capacity) {
    Rows->Items[Rows->Count].Label = Label;
    AsciiStrCopy (
      Rows->Items[Rows->Count].Value, sizeof (Rows->Items[Rows->Count].Value),
      Value
    );
    Rows->Count++;
  }
  FreePool (Value);
}

STATIC VOID
VersionText (
  IN OUT OABL_STRING *Text,
  IN UINT32           Version
)
{
  StringPrint (Text, "%u.%u", Version >> 16, Version & 0xFFFF);
}

// Returns "Text (raw size)", or NULL if Text is NULL. Frees Text.
STATIC CHAR8 *
Sized (
  IN CHAR8 *Text OPTIONAL,
  IN UINT64 Raw
)
{
  CHAR8 *Formatted;
  CHAR8 *Out;

  if (!Text) {
    return NULL;
  }
  Formatted = SysInfoFormatBytes (Raw);
  Out       = SPrintAlloc ("%s (%s)", Text, Formatted ? Formatted : "");
  FreePool (Formatted);
  FreePool (Text);
  return Out;
}

// Fills Rows with the device's details. Returns the number of rows.
STATIC UINTN
DeviceInfo (
  IN CONST MENU_STATE *M,
  OUT TEXT_LINE       *Rows,
  IN UINTN             Capacity
)
{
  LINE_LIST                           List = {Rows, 0, Capacity};
  QCOM_CHIP                           Chip;
  EFI_PLATFORMINFO_PLATFORM_INFO_TYPE Platform;
  EFI_PM_DEVICE_INFO_TYPE             Pmics[QCOM_PMICS_MAX];
  QCOM_CARDS                          Cards = {0};
  UINT64                              RamSize;
  UINT64                              StorageSize;
  UINT64                              CardSize;
  UINTN                               PmicCount;

  QuirksPrepareStorage (QuirksChipId (), gMenuEfiLog);
  Push (&List, "SoC", SysInfoSoc ());
  if (QcomChip (&Chip)) {
    OABL_STRING Text = {0};
    StringAppend (&Text, Chip.Name);
    if (!EFI_ERROR (Chip.Version.Status)) {
      StringAppend (&Text, " v");
      VersionText (&Text, Chip.Version.Value);
    }
    StringPrint (
      &Text, " \xc2\xb7 id %u \xc2\xb7 raw 0x%x", Chip.Id.Value,
      Chip.RawId.Value
    );
    Push (&List, gStrings->InfoChip, StringTake (&Text));
  }
  if (QcomPlatform (&Platform)) {
    OABL_STRING  Text = {0};
    CONST CHAR8 *Name = SysInfoPlatformName ((UINT32)Platform.platform);
    if (Name) {
      StringAppend (&Text, Name);
    } else {
      StringPrint (&Text, "0x%x", (UINT32)Platform.platform);
    }
    StringAppend (&Text, " v");
    VersionText (&Text, Platform.version);
    StringPrint (&Text, " \xc2\xb7 subtype %u", Platform.subtype);
    if (Platform.OEMVariantID) {
      StringPrint (&Text, " \xc2\xb7 OEM %u", Platform.OEMVariantID);
    }
    Push (&List, gStrings->InfoPlatform, StringTake (&Text));
  }
  PmicCount = QcomPmics (Pmics);
  {
    OABL_STRING Text = {0};
    for (UINTN Index = 0; Index < PmicCount; Index++) {
      StringPrint (
        &Text, "%s0x%x %u.%u", Index ? ", " : "",
        (UINT32)Pmics[Index].PmicModel, Pmics[Index].PmicAllLayerRevision,
        Pmics[Index].PmicMetalRevision
      );
    }
    Push (&List, gStrings->InfoPmic, StringTake (&Text));
  }
  SysInfoRawSizes (&RamSize, &StorageSize, &CardSize);
  Push (&List, gStrings->InfoRam, Sized (SysInfoRam (), RamSize));
  Push (&List, gStrings->InfoStorage, Sized (SysInfoStorage (), StorageSize));
  QcomCards (&Cards);
  {
    // UFS has one card per LUN. List the device once.
    OABL_STRING Text = {0};
    OABL_STRING Last = {0};
    BOOLEAN     Any  = FALSE;
    for (UINTN Index = 0; Index < Cards.Count; Index++) {
      OABL_STRING      One  = {0};
      CONST QCOM_CARD *Card = &Cards.Items[Index];
      if (Card->Removable) {
        continue;
      }
      StringPrint (&One, "%s \xc2\xb7 ", Card->Kind ? Card->Kind : "");
      if (!Card->Inquiry || !Card->Inquiry[0]) {
        StringPrint (&One, "mfr 0x%x", Card->MfrId);
      } else {
        StringAppend (&One, Card->Inquiry);
      }
      if (!Any || !AsciiStrEq (StringGet (&One), StringGet (&Last))) {
        StringPrint (&Text, "%s%s", Any ? ", " : "", StringGet (&One));
        StringClear (&Last);
        StringAppend (&Last, StringGet (&One));
      }
      Any = TRUE;
      StringFree (&One);
    }
    StringFree (&Last);
    Push (&List, gStrings->InfoStorageChip, StringTake (&Text));
  }
  QcomCardsFree (&Cards);
  {
    CHAR8 *Sd = Sized (SysInfoSdCard (), CardSize);
    Push (
      &List, gStrings->SdCard, Sd ? Sd : AsciiStrDup (gStrings->NotInserted)
    );
  }
  if (M->DisplayW > 0) {
    Push (
      &List, gStrings->InfoDisplay,
      SPrintAlloc (
        "%llu \xc3\x97 %llu", (UINT64)M->DisplayW, (UINT64)M->DisplayH
      )
    );
  }
  {
    CHAR8 *Panel = SysInfoPanel (M->DisplayW, M->DisplayH);
    Push (
      &List, gStrings->InfoPanel,
      Panel ? Panel : AsciiStrDup (gStrings->Unknown)
    );
  }
  // XBL's DSI panel detection, as it hands it to the kernel.
  Push (&List, "DSI", QcomDisplayPanelConfig ());
  Push (&List, gStrings->InfoAndroid, SysInfoAndroidBuild ());
  Push (
    &List, gStrings->InfoModel,
    AsciiStrDup (M->Stored.Model[0] ? M->Stored.Model : gStrings->NotSet)
  );
  Push (
    &List, gStrings->InfoBootloader,
    SPrintAlloc ("OpenABL %s", M->AblVersion[0] ? M->AblVersion : MENU_VERSION)
  );
  {
    OABL_STRING Text     = {0};
    CHAR8      *Firmware = Utf16ToStr (gST->FirmwareVendor);
    StringAppend (&Text, Firmware ? Firmware : "");
    FreePool (Firmware);
    StringAppendChar (&Text, ' ');
    VersionText (&Text, gST->FirmwareRevision);
    Push (&List, gStrings->InfoUefi, StringTake (&Text));
  }
  return List.Count;
}

// Log screen

// The ABL keeps the last 32 KiB of its log.
#define LOG_MAX   (32u << 10)
#define LOG_LINES 400

// Splits the log into its newest LOG_LINES non-blank lines. The first may
// be cut short by the ABL's buffer. Returns the number of lines.
STATIC UINTN
LogLines (
  IN CONST OABL_BUFFER *Raw,
  OUT CHAR8           **Lines
)
{
  CHAR8    *Text = Utf8Lossy (Raw->Data, Raw->Len);
  OABL_TEXT Rest;
  OABL_TEXT Piece;
  BOOLEAN   Done  = FALSE;
  UINTN     Count = 0;

  if (!Text) {
    return 0;
  }
  Rest = TextOf (Text);
  while (TextNextSplit (&Rest, '\n', &Done, &Piece)) {
    while (Piece.Len && Piece.Ptr[Piece.Len - 1] == '\r') {
      Piece.Len--;
    }
    if (!Piece.Len) {
      continue;
    }
    if (Count == LOG_LINES) {
      FreePool (Lines[0]);
      for (UINTN Index = 1; Index < Count; Index++) {
        Lines[Index - 1] = Lines[Index];
      }
      Count--;
    }
    Lines[Count] = TextDup (Piece);
    if (Lines[Count]) {
      Count++;
    }
  }
  FreePool (Text);
  return Count;
}

// Commands

// Returns TRUE if Start Linux may boot without a restart. Only from
// fastboot's menu. Android, the alternate Volume Up boot, and a USB boot
// on an ABL without USB host need a restart.
STATIC BOOLEAN
MayStartHere (IN MENU_STATE *M)
{
  MENU_HOST_STATE State;
  BOOLEAN         Ok;

  Ok = gFastbootUp && !EFI_ERROR (MenuHostState (&M->Host, &State)) &&
       !State.StartAndroid && !State.AltVolumeBoot &&
       (State.Settings.BootSource != BOOT_SOURCE_USB ||
        (State.Flags & OPENABL_MENU_STATE_USB_HOST));
  MenuLog ("Start Linux in this boot: %s", Ok ? "yes" : "no, a restart");
  return Ok;
}

// Returns TRUE if the boot mode is Linux, no device model is set and the
// allowed drives have devicetrees to pick one from. FALSE if they can't be
// scanned now (USB boot source without live USB host).
STATIC BOOLEAN
NoModelButModels (IN OUT MENU_STATE *M)
{
  SCANNED_MODELS Found;
  BOOLEAN        Any;

  if (M->Stored.BootMode != BOOT_MODE_LINUX || M->Stored.Model[0]) {
    return FALSE;
  }
  if (EFI_ERROR (FindModels (M, TRUE, &Found))) {
    MenuLog ("no device model set; couldn't look for devicetrees");
    return FALSE;
  }
  Any = Found.Count > 0;
  MenuLog (
    "no device model set; %llu devicetree model(s) found", (UINT64)Found.Count
  );
  ModelsFree (&Found);
  return Any;
}

// How often the menu asks fastboot whether it wrote a partition.
#define REFRESH_FLASHED_MS 1000
// Longest the menu serves a busy USB storage host before a frame.
#define USB_STORAGE_BUSY_MS 100

// Looks for Linux and the boot entries again after something else wrote to
// storage, so they show without a restart.
STATIC VOID
Relook (IN OUT MENU_STATE *M)
{
  CONST GPT_CFW_PART *Parts;
  UINTN               Count;

  NestedDiskForget (gMenuEfiLog);
  UninstallForget ();
  M->Caps.CfwOnInternal =
    UninstallCfwOnInternal (QuirksChipId (), gMenuEfiLog);
  AppSetCaps (&mApp, &M->Caps);
  Count = UninstallCfwParts (&Parts);
  AppSetCfwParts (&mApp, Parts, Count);
#ifdef OABL_STANDARD_BOOT
  FillEntries (M, &mApp);
#endif
}

// Once fastboot has flashed or erased partitions and is idle, looks for
// Linux and the boot entries again. The ABL has reconnected the written
// partitions' filesystems by then.
STATIC VOID
RefreshFlashed (IN OUT MENU_STATE *M)
{
  if (MenuHostAction (&M->Host, OPENABL_MENU_ACTION_REFRESH_FLASHED) !=
      EFI_SUCCESS) {
    return;
  }
  MenuLog ("fastboot wrote to storage: looking for Linux again");
  Relook (M);
}

// USB storage

// Tells the app what the gadget reports. It redraws only on a change.
STATIC VOID
UsbStorageShow (VOID)
{
  USB_STORAGE_STATUS Status;
  USB_STORAGE_VIEW   View;

  UsbStorageGetStatus (&Status);
  View = (USB_STORAGE_VIEW){
    .Connected = Status.Connected,
    .Ejected   = Status.Ejected,
    .Bytes     = Status.Bytes,
  };
  AppSetUsbStorage (&mApp, &View);
}

// The drive code's name for Target.
STATIC USB_STORAGE_TARGET
UsbStorageTargetOf (IN USB_TARGET Target)
{
  if (Target >= USB_TARGET_LUN0) {
    return (USB_STORAGE_TARGET)(USB_STORAGE_LUN0 + (Target - USB_TARGET_LUN0));
  }
  return Target == USB_TARGET_SD_CARD ? USB_STORAGE_SD_CARD
                                      : USB_STORAGE_USERDATA;
}

// Looks for the drives USB storage can share: userdata, the SD card and
// internal storage's LUNs.
STATIC VOID
UsbStorageLook (IN OUT MENU_STATE *M)
{
  BOOLEAN Can = !M->BootPicker && gFastbootUp;

  M->Caps.UsbStorage       = Can && UsbStorageAvailable (USB_STORAGE_USERDATA);
  M->Caps.UsbStorageSdCard = Can && UsbStorageAvailable (USB_STORAGE_SD_CARD);
  M->Caps.UsbStorageLuns = 0;
  if (Can && UsbStorageAvailable (USB_STORAGE_LUN0)) {
    M->Caps.UsbStorageLuns =
      (UINT8)UsbStorageLuns (M->Caps.UsbStorageLunBytes, SETTINGS_MAX_LUNS);
  }
}

// Shares Target (userdata, the SD card or a LUN) over USB in place of
// fastboot's gadget. USB host, if the menu has it up, goes down first, as
// it holds the same controller.
STATIC VOID
UsbStorageOn (
  IN OUT MENU_STATE *M,
  IN USB_TARGET      Target
)
{
  EFI_STATUS Status;

  if (gUsbLive) {
    UsbHost (M, FALSE);
  }
  Status = Act (M, OPENABL_MENU_ACTION_GADGET_PAUSE);
  if (Status != EFI_SUCCESS) {
    AppOnFailed (&mApp, gStrings->UsbStorageFailed);
    return;
  }
  Status = UsbStorageStart (UsbStorageTargetOf (Target), gMenuEfiLog);
  if (Status != EFI_SUCCESS) {
    MenuLog ("USB storage didn't start: %s", MENU_STATUS (Status));
    Act (M, OPENABL_MENU_ACTION_GADGET_RESUME);
    AppOnFailed (&mApp, gStrings->UsbStorageFailed);
    return;
  }
  UsbStorageShow ();
}

// Takes the drive back and resumes fastboot. The computer may have changed
// anything on it, Linux included, so it is looked at again.
STATIC VOID
UsbStorageOff (IN OUT MENU_STATE *M)
{
  if (!UsbStorageActive ()) {
    return;
  }
  UsbStorageStop ();
  Act (M, OPENABL_MENU_ACTION_GADGET_RESUME);
  // The card may have been taken out meanwhile.
  UsbStorageLook (M);
  Relook (M);
}

// Drops boot, restart bootloader and power off while fastboot is busy, in
// the frame they are picked. Act checks every restart again when it runs.
STATIC COMMAND
CheckFlash (
  IN CONST MENU_STATE *M,
  IN COMMAND         Command
)
{
  BOOLEAN Boot = Command.Kind == COMMAND_BOOT ||
                 Command.Kind == COMMAND_BOOT_ENTRY;
  // USB storage pauses fastboot, which would cut a download short.
  BOOLEAN Storage = Command.Kind == COMMAND_USB_STORAGE_START;
  BOOLEAN FlashSensitive =
    Boot || Storage || Command.Kind == COMMAND_POWER_OFF ||
    (Command.Kind == COMMAND_REBOOT && Command.Arg == REBOOT_LOADER);

  if (!FlashSensitive || !FlashInProgress (M)) {
    return Command;
  }
  if (Boot && mApp.Screen == SCREEN_BOOTING) {
    mApp.Screen =
      Command.Kind == COMMAND_BOOT_ENTRY ? SCREEN_ENTRIES : SCREEN_MENU;
  }
  if (Storage && mApp.Screen == SCREEN_USB_STORAGE) {
    mApp.Screen = SCREEN_MENU;
  }
  AppNotify (&mApp, gStrings->FlashInProgress);
  return (COMMAND){0};
}

// Runs a command. Returns TRUE to leave the menu, for Start Linux to boot
// without a restart.
STATIC BOOLEAN
RunCommand (
  IN OUT MENU_STATE *M,
  IN COMMAND         Command
)
{
  switch (Command.Kind) {
  case COMMAND_NONE:
    break;
  // Where possible, leave the menu with the start frame up and boot without
  // a restart. Otherwise START restarts and boots, and the host only
  // returns if it couldn't.
  case COMMAND_BOOT:
  case COMMAND_BOOT_ENTRY: {
    EFI_STATUS   Status;
    CONST CHAR8 *Args[1];
    CHAR8        Why[192];

#ifdef OABL_STANDARD_BOOT
    if (Command.Kind == COMMAND_BOOT_ENTRY &&
        (UINTN)Command.Arg < mApp.EntryCount) {
      PickEntry ((UINTN)Command.Arg);
    }
#endif
    // Linux with no device model: if the drives have devicetrees to pick
    // from, ask for one instead of booting.
    if (!M->BootPicker && NoModelButModels (M)) {
      AppOnBootResult (&mApp, FALSE, BOOT_ERROR_NO_MODEL, NULL);
      break;
    }
    // Before a boot, the boot goes on as soon as the menu leaves.
    if (M->BootPicker || (StartsHere (M) && MayStartHere (M))) {
      // Shut down as when the ABL asks the menu to leave.
      return TRUE;
    }
    Status  = Act (M, OPENABL_MENU_ACTION_START);
#ifdef OABL_STANDARD_BOOT
    // The restart didn't happen: don't leave the pick for a later Start.
    SettingsFlagSet (SETTINGS_FLAG_BOOT_ENTRY_ONCE, NULL, 0);
#endif
    if (Status == EFI_NOT_READY) {
      // A flash started after CheckFlash. Act said so.
      if (Command.Kind == COMMAND_BOOT_ENTRY) {
        mApp.Screen = SCREEN_ENTRIES;
      }
      break;
    }
    Args[0] = MENU_STATUS (Status);
    LangFill (Why, sizeof (Why), gStrings->AblRestartFailed, Args, 1);
    AppOnBootResult (&mApp, FALSE, BOOT_ERROR_LOAD_FAILED, Why);
    break;
  }
  case COMMAND_SAVE_SETTINGS: {
    SETTINGS     Want    = mApp.Settings;
    SETTINGS     Was     = M->Stored;
    CONST CHAR8 *Failure = Save (M, &Want);
    AppSetSettings (&mApp, &M->Stored);
    AppSetCaps (&mApp, &M->Caps);
    if (!AsciiStrEq (M->Stored.Model, Was.Model) ||
        M->Stored.BootSource != Was.BootSource) {
      LearnModelRotation (M);
    }
#ifdef OABL_STANDARD_BOOT
    // Only these change what Start would try.
    if (M->Stored.BootMode != Was.BootMode ||
        M->Stored.BootSource != Was.BootSource) {
      FillEntries (M, &mApp);
    }
#endif
    if (Failure) {
      AppOnFailed (&mApp, Failure);
    }
    break;
  }
  case COMMAND_SCAN_MODELS: {
    MODEL     *Models = NULL;
    UINTN      Count  = 0;
    EFI_STATUS Status = Scan (M, &Models, &Count);

    if (!EFI_ERROR (Status)) {
      AppOnModels (&mApp, Models, Count);
    } else if (Status == EFI_NOT_READY) {
      // Fastboot owns the USB controller, so scan after a restart.
      Status = RestartToScan (M);
      if (Status != EFI_NOT_READY) {
        AppOnFailed (
          &mApp, Status == EFI_SUCCESS ? gStrings->RestartingToScan
                                       : gStrings->RestartToScanFailed
        );
      }
    } else {
      AppOnFailed (&mApp, gStrings->ModelScanFailed);
    }
    FreePool (Models);
    break;
  }
  case COMMAND_REBOOT: {
    UINT32     Action;
    EFI_STATUS Status;
    switch ((REBOOT_TARGET)Command.Arg) {
    case REBOOT_LOADER:
      Action = OPENABL_MENU_ACTION_RESTART_BOOTLOADER;
      break;
    case REBOOT_RECOVERY:
      Action = OPENABL_MENU_ACTION_RECOVERY;
      break;
    case REBOOT_EDL:
      Action = OPENABL_MENU_ACTION_EMERGENCY;
      break;
    case REBOOT_OTHER_SLOT:
      Action = OPENABL_MENU_ACTION_ALTERNATE_SLOT;
      break;
    default:
      Action = OPENABL_MENU_ACTION_START;
    }
    Status = Act (M, Action);
    if (Status != EFI_SUCCESS && Status != EFI_NOT_READY) {
      AppOnFailed (&mApp, gStrings->AblActionFailed);
    }
    break;
  }
  case COMMAND_POWER_OFF: {
    EFI_STATUS Status = Act (M, OPENABL_MENU_ACTION_POWER_OFF);

    if (Status != EFI_SUCCESS && Status != EFI_NOT_READY) {
      AppOnFailed (&mApp, gStrings->PowerOffFailed);
    }
    break;
  }
  case COMMAND_UNINSTALL_CFW: {
    SETTINGS     Want = M->Stored;
    UINT8        One  = 1;
    BOOLEAN      Android;
    BOOLEAN      Wipe;
    EFI_STATUS   Status;
    CONST CHAR8 *Args[1];
    CONST CHAR8 *Why;
    CHAR8        Text[192];

    // The GPT first: a failure there leaves everything as it was, where
    // asking for the wipe first could erase Android's data for nothing.
    Status = UninstallRun (gMenuEfiLog);
    if (Status != EFI_SUCCESS) {
      // UninstallRun's status says which step failed.
      Why = Status == EFI_NOT_FOUND          ? gStrings->UninstallNotFound
            : Status == EFI_VOLUME_CORRUPTED ? gStrings->UninstallUntrusted
            : Status == EFI_CRC_ERROR        ? gStrings->UninstallReadBack
            : Status == EFI_OUT_OF_RESOURCES ? gStrings->UninstallError
                                             : gStrings->UninstallWriteFailed;
      Args[0] = MENU_STATUS (Status);
      LangFill (Text, sizeof (Text), Why, Args, 1);
      AppOnUninstallFailed (&mApp, Text);
      break;
    }
    M->Caps.CfwOnInternal = FALSE;
    // Recovery starts in either boot mode, from misc's wipe request or the
    // reboot reason. Android is still made the boot mode first: if neither
    // reaches recovery, the next boot is Android's and doesn't look for the
    // Linux that's gone. The boot source stays: an SD card may still hold
    // Linux.
    Want.BootMode = BOOT_MODE_ANDROID;
    Android = !Save (M, &Want) && M->Stored.BootMode == BOOT_MODE_ANDROID;
    AppSetSettings (&mApp, &M->Stored);
    AppSetCaps (&mApp, &M->Caps);
    AppSetCfwParts (&mApp, NULL, 0);
    if (!Android) {
      // A restart would look for the Linux that's gone, so stay and say
      // what to do.
      MenuLog ("uninstall: Android couldn't be made the boot mode");
      AppOnUninstalled (&mApp, FALSE, FALSE);
      break;
    }
    // Android is the boot mode only for recovery: the boot after it puts
    // Linux back. Without the flag it stays Android until changed by hand.
    if (EFI_ERROR (
          SettingsFlagSet (SETTINGS_FLAG_LINUX_AFTER_RECOVERY, &One, 1)
        )) {
      MenuLog ("uninstall: Linux won't be the boot mode after recovery");
    }
    // Recovery formats userdata at its new size. Without the message it
    // still offers a factory reset by hand.
    Wipe = UninstallRequestWipe (gMenuEfiLog) == EFI_SUCCESS;
    // The restarting screen stays until the restart, which the firmware's
    // handles for the removed partitions don't outlive.
    AppOnUninstalled (&mApp, TRUE, Wipe);
    M->RestartAt = ClockNowMs () + UNINSTALL_RESTART_MS;
    break;
  }
  case COMMAND_OPEN_MENU:
    M->OpenMenu = TRUE;
    return TRUE;
  case COMMAND_USB_STORAGE_START:
    UsbStorageOn (M, (USB_TARGET)Command.Arg);
    break;
  case COMMAND_USB_STORAGE_STOP:
    UsbStorageOff (M);
    AppOnUsbStorageStopped (&mApp);
    break;
  case COMMAND_RESET_SETTINGS: {
    EFI_STATUS Status;

    // Before the reset, which Act's refusal of the restart would leave
    // half done.
    if (FlashInProgress (M)) {
      AppOnFailed (&mApp, gStrings->FlashInProgress);
      break;
    }
    // Every setting back to its default, from the restart on.
    if (SettingsReset () != EFI_SUCCESS) {
      AppOnFailed (&mApp, gStrings->DeveloperOptionsResetFailed);
      break;
    }
    Status = Act (M, OPENABL_MENU_ACTION_RESTART_BOOTLOADER);
    if (Status != EFI_SUCCESS && Status != EFI_NOT_READY) {
      AppOnFailed (&mApp, gStrings->AblActionFailed);
    }
    break;
  }
  case COMMAND_LOG: {
    OABL_BUFFER Raw   = {0};
    CHAR8     **Lines = AllocateZeroArray (LOG_LINES, sizeof (*Lines));
    UINTN       Count = 0;

    AblConsoleRead (LOG_MAX, &Raw);
    if (Lines) {
      Count = LogLines (&Raw, Lines);
    }
    BufferFree (&Raw);
    MenuLog ("log: %llu lines", (UINT64)Count);
    AppOnLog (&mApp, (CONST CHAR8 *CONST *)Lines, Count);
    for (UINTN Index = 0; Index < Count; Index++) {
      FreePool (Lines[Index]);
    }
    FreePool (Lines);
    break;
  }
  case COMMAND_DEVICE_INFO: {
    TEXT_LINE *Rows  = AllocateZeroArray (24, sizeof (*Rows));
    UINTN      Count = Rows ? DeviceInfo (M, Rows, 24) : 0;

    MenuLog ("device info: %llu lines", (UINT64)Count);
    for (UINTN Index = 0; Index < Count; Index++) {
      MenuLog ("  %s: %s", Rows[Index].Label, Rows[Index].Value);
    }
    AppOnDeviceInfo (&mApp, Rows, Count);
    FreePool (Rows);
    break;
  }
  }
  return FALSE;
}

// Menu loop

STATIC DISPLAY mDisplay;

STATIC VOID
BlitToPanel (
  IN CONST UINT32 *Px,
  IN UINT32        Stride,
  IN UINT32        X,
  IN UINT32        Y,
  IN UINT32        W,
  IN UINT32        H
)
{
  DisplayBlit (&mDisplay, Px, Stride, X, Y, W, H);
}

STATIC UINT32
NowMs (VOID)
{
  return (UINT32)ClockNowMs ();
}

// Commands waiting to run, oldest first.
typedef struct _PENDING_COMMANDS {
  COMMAND Items[8];
  UINTN   Count;
} PENDING_COMMANDS;

// Queues Command, unless it is COMMAND_NONE or the queue is full.
STATIC VOID
Pend (
  IN OUT PENDING_COMMANDS *Pending,
  IN COMMAND               Command
)
{
  if (Command.Kind != COMMAND_NONE &&
      Pending->Count < sizeof (Pending->Items) / sizeof (*Pending->Items)) {
    Pending->Items[Pending->Count++] = Command;
  }
}

// Takes the oldest command off a non-empty queue.
STATIC COMMAND
NextPending (IN OUT PENDING_COMMANDS *Pending)
{
  COMMAND Command = Pending->Items[0];

  for (UINTN Index = 1; Index < Pending->Count; Index++) {
    Pending->Items[Index - 1] = Pending->Items[Index];
  }
  Pending->Count--;
  return Command;
}

// Runs the menu, or with BootPicker only Boot entries before a boot,
// counting down TimeoutS (0 for none) to the default.
STATIC MENU_END
RunMenu (
  IN CONST MENU_HOST *Host,
  IN BOOLEAN          StartModels,
  IN UINT8            CameBack,
  IN BOOLEAN          BootPicker,
  IN UINT32           TimeoutS
)
{
  STATIC MENU_STATE M;
  STATIC CHAR8      Version[64];
  DEVICE_INFO       Info;
  PENDING_COMMANDS  Pending = {0};
  PANEL             Panel;
  SCHEME            Scheme;
  QCOM_CHIP         Chip;
  UINT16            Rotation;
  UINT16            FirmwareRotation;
  EFI_STATUS        Status;
  UINTN             PanelW;
  UINTN             PanelH;

  mKeys  = InputKeysNew ();
  Status = MenuNew (&M, Host, StartModels, CameBack, &Info);
  if (EFI_ERROR (Status)) {
    MenuLog ("reading the ABL's state failed: %s", MENU_STATUS (Status));
    return (MENU_END){MENU_END_FAILED, Status};
  }
  M.BootPicker = BootPicker;
  // Only with fastboot's gadget to stand in for, which Boot entries before
  // a boot doesn't have.
  UsbStorageLook (&M);
  if (!BootPicker && M.CameBack == MENU_START_RESULT_NO_USB) {
    // USB host didn't come up (no drive, or XBL kept the core). Restart, so
    // the next boot brings it up before fastboot.
    MenuLog (
      "Start Linux: USB host didn't come up in this boot; restarting for it"
    );
    // Returns only if the restart failed, and then the menu runs.
    Act (&M, OPENABL_MENU_ACTION_START);
  }
  if (!StartModels) {
    LearnModelRotation (&M);
  }
  Status = DisplayOpen (&mDisplay);
  if (EFI_ERROR (Status)) {
    MenuHostLog (&M.Host, "openabl-menu: no graphics output");
    return (MENU_END){MENU_END_FAILED, Status};
  }
  DisplaySize (&mDisplay, &PanelW, &PanelH);
  Panel = (PANEL){.W       = (UINT32)PanelW,
                  .H       = (UINT32)PanelH,
                  .Present = BlitToPanel,
                  .Now     = NowMs};
  if (!ViewInit (&Panel, gOablAssetFont, gOablAssetFontSize)) {
    MenuHostLog (&M.Host, "openabl-menu: the font didn't load");
    ViewDone ();
    return (MENU_END){MENU_END_FAILED, EFI_LOAD_ERROR};
  }
  Scheme     = QcomChip (&Chip) ? SCHEME_HANDHELD : SCHEME_KEYBOARD;
  M.DisplayW = PanelW;
  M.DisplayH = PanelH;
  // The header shows the ABL's version.
  AsciiStrCopy (
    Version, sizeof (Version), M.AblVersion[0] ? M.AblVersion : MENU_VERSION
  );
  AppInit (&mApp, &M.Stored, &M.Caps, &Info, Scheme, Version);
  {
    CONST GPT_CFW_PART *Parts;
    UINTN               Count = UninstallCfwParts (&Parts);
    AppSetCfwParts (&mApp, Parts, Count);
  }
#ifdef OABL_STANDARD_BOOT
  FillEntries (&M, &mApp);
#endif
  AppSetPhysicalSize (&mApp, (UINT32)PanelW, (UINT32)PanelH);
  if (QcomFirmwarePanelRotation (PanelW, PanelH, &FirmwareRotation)) {
    AppSetFirmwareRotation (&mApp, FirmwareRotation);
    if (FirmwareRotation != 0) {
      MenuLog ("XBL turns the panel by %u\xc2\xb0", FirmwareRotation);
    }
  }
  ClearPanelTurnForModel (&mApp);
  if (BootPicker) {
    if (!mApp.EntryCount) {
      MenuLog ("Boot entries: nothing to pick from, booting");
      ViewDone ();
      return (MENU_END){MENU_END_START_HERE, EFI_SUCCESS};
    }
    AppStartEntries (&mApp, ClockNowMs (), TimeoutS);
  } else {
    AppStart (&mApp, ClockNowMs ());
  }
  {
    BOOLEAN    Ok;
    BOOT_ERROR Error;
    if (!BootPicker && CameBackShown (&M, &Ok, &Error)) {
      AppOnBootResult (&mApp, Ok, Error, NULL);
    }
  }
  if (StartModels) {
    Pend (&Pending, AppOpenModels (&mApp));
  }
  Rotation = AppDesiredRotation (&mApp);
  MenuLog (
    "display %llux%llu, rotation %u", (UINT64)PanelW, (UINT64)PanelH, Rotation
  );

  gST->ConOut->ClearScreen (gST->ConOut);
  gST->ConOut->EnableCursor (gST->ConOut, FALSE);
  // Ignore a key still held from opening the menu.
  InputKeysHeldAtStart (&mKeys, ClockNowMs ());
  ViewRotate (Rotation);
  mApp.Dirty = TRUE;

  for (;;) {
    UINT64       Now = ClockNowMs ();
    UINT64       Until;
    UINT64       Busy;
    INPUT_EVENTS Events = {0};
    COMMAND      Command;
    UINT16       Want;

    mKeys.Reverse = mApp.Settings.ReverseVolume;
    InputKeysPoll (&mKeys, Now, &Events);
    // Once an uninstall waits to restart into recovery, keys and timers do
    // nothing, so its settings can't be changed back before the wipe.
    for (UINTN Index = 0; Index < Events.Count && !M.RestartAt; Index++) {
      Pend (&Pending, CheckFlash (&M, AppInput (&mApp, Events.Items[Index])));
    }
    VecFree (&Events);
    {
      COMMAND Tick = AppTick (&mApp, Now);
      if (!M.RestartAt) {
        Pend (&Pending, CheckFlash (&M, Tick));
      }
    }
    Command = Pending.Count ? CheckFlash (&M, NextPending (&Pending))
                            : (COMMAND){0};
    // Picking a model can give a rotation.
    ClearPanelTurnForModel (&mApp);
    Want = AppDesiredRotation (&mApp);
    if (Want != Rotation) {
      MenuLog ("rotation -> %u", Want);
      Rotation = Want;
      ViewRotate (Rotation);
      mApp.Dirty = TRUE;
    }
    if (mApp.Dirty) {
      ViewSync (&mApp);
    }
    ViewRun ();
    if (M.RestartAt && ClockNowMs () >= M.RestartAt) {
      MenuLog ("restarting into recovery");
      Act (&M, OPENABL_MENU_ACTION_RECOVERY);
      // The ABL reads misc's boot-recovery on any restart.
      InputKeysClose (&mKeys);
      gRT->ResetSystem (EfiResetCold, EFI_SUCCESS, 0, NULL);
    }
    // Commands run after the frame is on screen.
    if (Command.Kind != COMMAND_NONE) {
      ViewSettle ();
      if (RunCommand (&M, Command)) {
        InputKeysClose (&mKeys);
        ViewDone ();
        return (MENU_END){
          M.OpenMenu ? MENU_END_OPEN_MENU : MENU_END_START_HERE, EFI_ABORTED
        };
      }
      // The key that started a slow command can still be reported.
      InputKeysAfterBusy (&mKeys, ClockNowMs ());
      continue;
    }
    if (gFastbootUp && !M.RestartAt && !UsbStorageActive () &&
        ClockNowMs () >= M.RefreshAt) {
      M.RefreshAt = ClockNowMs () + REFRESH_FLASHED_MS;
      RefreshFlashed (&M);
    }
    // Give idle time to fastboot, or to USB storage in its place. The ABL
    // serves one USB event per poll, and a download needs polls back to
    // back. While the computer keeps USB storage busy, the window stretches
    // up to USB_STORAGE_BUSY_MS, so commands don't wait on keys and frames.
    Until = ClockNowMs () + 8;
    Busy  = ClockNowMs () + USB_STORAGE_BUSY_MS;
    for (;;) {
      if (UsbStoragePoll ()) {
        Until = MIN (ClockNowMs () + 8, Busy);
      }
      Status = MenuHostPoll (&M.Host);
      if (Status != EFI_SUCCESS) {
        MenuLog ("the ABL asked to leave (%s)", MENU_STATUS (Status));
        UsbStorageOff (&M);
        InputKeysClose (&mKeys);
        ViewDone ();
        return (MENU_END){MENU_END_LEFT, Status};
      }
      if (ClockNowMs () >= Until) {
        break;
      }
    }
    if (UsbStorageActive ()) {
      UsbStorageShow ();
    }
  }
}

MENU_END
MenuRun (
  IN CONST MENU_HOST *Host,
  IN BOOLEAN          StartModels,
  IN UINT8            CameBack
)
{
  return RunMenu (Host, StartModels, CameBack, FALSE, 0);
}

MENU_END
MenuRunEntries (
  IN CONST MENU_HOST *Host,
  IN UINT32           TimeoutS
)
{
  return RunMenu (Host, FALSE, MENU_START_RESULT_NONE, TRUE, TimeoutS);
}

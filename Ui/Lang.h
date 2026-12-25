/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026-present Open Handheld Collective
 *   https://github.com/OpenHandheldCollective
 */

/**
  Lang - the menu's strings, in every language the menu offers.

  Each language is a LANG_STRINGS table in its own file in Ui/Lang/, listed
  in Ui/Lang/Languages.h. The Language setting picks one at run time. The
  font faces are made from these strings at build time: Montserrat for
  Latin, Greek and Cyrillic, and a CJK face for the rest. {}, {0} and {1}
  mark where LangFill puts values.
*/

#ifndef __UI_LANG_H__
#define __UI_LANG_H__

#include "Base/OablBase.h"
#include "Ui/Lang/Languages.h"

#define LANG_ID_ENTRY(Id, Symbol) Id,

// The languages, in LANG_LIST order. Only held in memory: the Language
// setting is stored as the language's Symbol.
typedef enum { LANG_LIST (LANG_ID_ENTRY) LANG_COUNT } LANG_ID;

// Only pointers to strings, so LangSet can fill a language's gaps one by
// one. A string a language leaves out (NULL) is shown in English.
typedef struct _LANG_STRINGS {
  // The language's name in itself, for the Language setting. Required.
  CONST CHAR8 *Name;
  CONST CHAR8 *Language;
  CONST CHAR8 *LanguageExplain;
  CONST CHAR8 *SectionBoot;
  CONST CHAR8 *SectionSettings;
  CONST CHAR8 *SectionSystem;
  CONST CHAR8 *Start;
  CONST CHAR8 *StartLinux;
  CONST CHAR8 *StartAndroid;
  CONST CHAR8 *BootEntries;
  CONST CHAR8 *DefaultFile;
  CONST CHAR8 *RestartBootloader;
  CONST CHAR8 *RecoveryMode;
  CONST CHAR8 *Edl;
  CONST CHAR8 *OtherSlot;
  CONST CHAR8 *BootMode;
  CONST CHAR8 *AblMode;
  CONST CHAR8 *Verbose;
  CONST CHAR8 *Silent;
  CONST CHAR8 *VolumeUp;
  CONST CHAR8 *VolLinuxExternal;
  CONST CHAR8 *VolRecovery;
  CONST CHAR8 *ReverseVolume;
  CONST CHAR8 *BootSource;
  CONST CHAR8 *Auto;
  CONST CHAR8 *Internal;
  CONST CHAR8 *SdCard;
  CONST CHAR8 *Charging;
  CONST CHAR8 *On;
  CONST CHAR8 *Off;
  CONST CHAR8 *Rotation;
  CONST CHAR8 *RotationAuto;
  CONST CHAR8 *DeviceModel;
  CONST CHAR8 *NotSet;
  CONST CHAR8 *UninstallCfw;
  CONST CHAR8 *PowerOff;
  CONST CHAR8 *ToastTargetExited;
  CONST CHAR8 *ToastAndroidInAbl;
  CONST CHAR8 *ToastFirmwareDt;
  CONST CHAR8 *ToastModelSet;
  CONST CHAR8 *LookingOn;
  CONST CHAR8 *SrcFirstDrive;
  CONST CHAR8 *SrcInternal;
  CONST CHAR8 *SrcSd;
  CONST CHAR8 *Countdown;
  CONST CHAR8 *AnyKeyToStay;
  CONST CHAR8 *InfoRam;
  CONST CHAR8 *InfoStorage;
  CONST CHAR8 *InfoDisplay;
  CONST CHAR8 *InfoModel;
  CONST CHAR8 *InfoPanel;
  CONST CHAR8 *DeviceInfo;
  CONST CHAR8 *Log;
  CONST CHAR8 *DeveloperOptions;
  CONST CHAR8 *DeveloperOptionsUsbLive;
  CONST CHAR8 *DeveloperOptionsQuiesce;
  CONST CHAR8 *DeveloperOptionsPanelLines;
  CONST CHAR8 *DeveloperOptionsBootLog;
  CONST CHAR8 *DeveloperOptionsSdDiagnostics;
  CONST CHAR8 *RetrainMemory;
  CONST CHAR8 *RetrainFailed;
  CONST CHAR8 *DeveloperOptionsReset;
  CONST CHAR8 *DeveloperOptionsResetFailed;
  CONST CHAR8 *DeveloperOptionsStepsAway;
  CONST CHAR8 *DeveloperOptionsStepAway;
  CONST CHAR8 *DeveloperOptionsUnlocked;
  CONST CHAR8 *InfoChip;
  CONST CHAR8 *InfoPlatform;
  CONST CHAR8 *InfoPmic;
  CONST CHAR8 *InfoStorageChip;
  CONST CHAR8 *InfoAndroid;
  CONST CHAR8 *InfoBootloader;
  CONST CHAR8 *InfoUefi;
  CONST CHAR8 *HintMove;
  CONST CHAR8 *HintSelect;
  CONST CHAR8 *HintBack;
  CONST CHAR8 *NoDeviceTrees;
  CONST CHAR8 *OneModel;
  CONST CHAR8 *NModels;
  CONST CHAR8 *Current;
  CONST CHAR8 *FirmwareDefault;
  CONST CHAR8 *Back;
  CONST CHAR8 *ModelExplain;
  CONST CHAR8 *FirmwareDtExplain;
  CONST CHAR8 *ShowAllDts;
  CONST CHAR8 *ShowAllDtsExplain;
  CONST CHAR8 *FoundIn;
  CONST CHAR8 *EntriesExplain;
  CONST CHAR8 *NoTriesLeft;
  CONST CHAR8 *Default;
  CONST CHAR8 *BackToMenu;
  CONST CHAR8 *LookingForDts;
  CONST CHAR8 *FewSeconds;
  CONST CHAR8 *StartingAndroid;
  CONST CHAR8 *StartingLinux;
  CONST CHAR8 *Starting;
  CONST CHAR8 *ErrNoImageTitle;
  CONST CHAR8 *ErrNoImageMsg;
  CONST CHAR8 *ErrNoImageHint;
  CONST CHAR8 *ErrNoModelMsg;
  CONST CHAR8 *ErrLoadTitle;
  CONST CHAR8 *ErrLoadHint;
  CONST CHAR8 *ErrAndroidTitle;
  CONST CHAR8 *ErrAndroidMsg;
  CONST CHAR8 *ErrAndroidHint;
  CONST CHAR8 *ErrAndroidFailedTitle;
  CONST CHAR8 *ErrAndroidFailedMsg;
  CONST CHAR8 *ErrAndroidFailedHint;
  CONST CHAR8 *PressAnyKeyMenu;
  CONST CHAR8 *PressAnyKeyModel;
  CONST CHAR8 *ConfirmUninstallTitle;
  CONST CHAR8 *ConfirmUninstallMsg;
  CONST CHAR8 *ConfirmUninstall;
  CONST CHAR8 *ConfirmUninstallFinalTitle;
  CONST CHAR8 *ConfirmUninstallFinalMsg;
  CONST CHAR8 *ConfirmUninstallFinal;
  CONST CHAR8 *ConfirmEdlTitle;
  CONST CHAR8 *ConfirmEdlMsg;
  CONST CHAR8 *ConfirmEdl;
  CONST CHAR8 *ConfirmRetrainTitle;
  CONST CHAR8 *ConfirmRetrainMsg;
  CONST CHAR8 *ConfirmRetrain;
  CONST CHAR8 *Cancel;
  CONST CHAR8 *AblSettingFailed;
  CONST CHAR8 *AblModelFailed;
  CONST CHAR8 *AblNotAnswering;
  CONST CHAR8 *AblRestartFailed;
  CONST CHAR8 *RestartingToScan;
  CONST CHAR8 *RestartToScanFailed;
  CONST CHAR8 *ModelScanFailed;
  CONST CHAR8 *AblActionFailed;
  CONST CHAR8 *PowerOffFailed;
  CONST CHAR8 *FlashInProgress;
  CONST CHAR8 *RestartingRecovery;
  CONST CHAR8 *CfwRemoved;
  CONST CHAR8 *WipeInRecovery;
  CONST CHAR8 *UninstallFailed;
  CONST CHAR8 *Uninstalling;
  CONST CHAR8 *DontTurnOff;
  CONST CHAR8 *UpdatingOpenAbl; // {} is the version being installed
  CONST CHAR8 *UpdatedOpenAbl; // {} is the version just installed
  CONST CHAR8 *UpdateRestarting;
  CONST CHAR8 *UpdateFailed;
  CONST CHAR8 *UpdateCopyAgain; // the staged files were removed
  CONST CHAR8 *UpdateNotWritten; // why it failed: anything else
  CONST CHAR8 *UpdateTooLarge;
  CONST CHAR8 *UpdateWrongDevice; // another chipset, MBN version or signature
  CONST CHAR8 *UpdateDamaged; // SHA-256 or no .sha256
  CONST CHAR8 *UninstallNotFound;
  CONST CHAR8 *UninstallUntrusted;
  CONST CHAR8 *UninstallWriteFailed;
  CONST CHAR8 *UninstallReadBack;
  CONST CHAR8 *UninstallError;
  CONST CHAR8 *ErrWipeTitle;
  CONST CHAR8 *WipeByHand;
  CONST CHAR8 *Unknown;
  CONST CHAR8 *NotInserted;
  CONST CHAR8 *SrcAblScan;
  CONST CHAR8 *EntryType1;
  CONST CHAR8 *EntryUki;
  CONST CHAR8 *InternalStorage;
  CONST CHAR8 *RemovableStorage;
  CONST CHAR8 *UsbStorage;
  CONST CHAR8 *UsbStorageTitle;
  CONST CHAR8 *UsbStorageWaiting;
  CONST CHAR8 *UsbStorageConnected;
  CONST CHAR8 *UsbStorageEjected;
  CONST CHAR8 *UsbStorageHint;
  CONST CHAR8 *UsbStorageStop;
  CONST CHAR8 *UsbStorageNotEjected;
  CONST CHAR8 *UsbStorageStopped;
  CONST CHAR8 *UsbStorageFailed;
  CONST CHAR8 *UsbStorageChoose; // above the drives to share
} LANG_STRINGS;

#define LANG_TABLE_DECL(Id, Symbol) extern CONST LANG_STRINGS gLang##Symbol;
LANG_LIST (LANG_TABLE_DECL)

// Strings in the current language, English until LangSet.
extern CONST LANG_STRINGS *gStrings;

// Switches the strings to Lang. An unknown Lang is English.
VOID
LangSet (IN UINT8 Lang);

// Returns Lang's name, in Lang.
CONST CHAR8 *
LangName (IN UINT8 Lang);

// Returns the language whose LANG_LIST Symbol is Symbol ("ZhHans"), or
// LANG_COUNT if none is.
UINT8
LangFromSymbol (IN CONST CHAR8 *Symbol);

// Writes Template to Out with Args filled in. {} takes the next argument
// and {0} or {1} a given one, so word order can differ between languages.
// Placeholders past ArgCount are left empty.
VOID
LangFill (
  OUT CHAR8             *Out,
  IN UINTN               Cap,
  IN CONST CHAR8        *Template,
  IN CONST CHAR8 *CONST *Args,
  IN UINTN               ArgCount
);

#endif
